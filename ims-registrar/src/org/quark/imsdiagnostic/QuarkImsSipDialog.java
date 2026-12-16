package org.quark.imsdiagnostic;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.UUID;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

import static org.quark.imsdiagnostic.QuarkImsOutgoingCallChannel.State;

/** SIP dialog on one already authenticated, protected IMS transport. */
public final class QuarkImsSipDialog implements QuarkImsOutgoingCallChannel.Backend {
    public interface Signaling {
        boolean ready();
        void send(String message) throws IOException;
        default void reply(String message) throws IOException { send(message); }
    }

    public interface Media {
        boolean ready();
        String prepareOffer() throws IOException;
        boolean start(String answer) throws IOException;
        default void setCallId(long callId) {}
        default boolean canAnswer() { return false; }
        default String prepareAnswer(String offer) throws IOException { throw new IOException("Incoming media unavailable"); }
        default boolean startIncoming() throws IOException { return false; }
        void stop();
    }

    private static final Pattern CONTACT = Pattern.compile("<(sips?:[^<>\\s]+)>");
    private static final Pattern STATUS = Pattern.compile("^SIP/2[.]0 ([1-6][0-9]{2})(?: .*)?$");
    private final Signaling signaling;
    private final Media media;
    private final QuarkImsSipOrigination.Route registration;
    private String local;
    private final String contact;
    private final String pcscf;
    private String securityVerify;

    private long id;
    private State state = State.IDLE;
    private String invite;
    private String callId;
    private String peerTo;
    private String peerContact;
    private List<String> dialogRoutes;
    private int localSequence;
    private int lastRseq;
    private static final long SIP_T1_MS = 500;
    private static final long INVITE_TIMEOUT_MS = 64 * SIP_T1_MS;
    private long inviteDeadlineMs;
    private long nextInviteMs;
    private long inviteRetryMs;
    private boolean provisional;
    private boolean cancelRequested;
    private boolean cancelSent;
    private boolean localByeSent;
    private String pendingBye;
    private String earlyAnswer;
    private String earlyAnswerTag;
    private long byeDeadlineMs;
    private long nextByeMs;
    private long byeRetryMs;
    private String invitedLocalTo;
    private String incomingBranch;
    private String incomingSequence;
    private String incomingCallerId;
    private String incomingAnswer;
    private String incomingReply;
    private boolean tryingReliable;
    private boolean accepted;
    private boolean waitingAck;
    private long incomingDeadline;
    private long nextReply;
    private long retryMs;


    public QuarkImsSipDialog(Signaling signaling, Media media, QuarkImsSipOrigination.Route registration,
            String local, String pcscf) {
        this(signaling, media, registration, local, local, pcscf);
    }

    public QuarkImsSipDialog(Signaling signaling, Media media, QuarkImsSipOrigination.Route registration,
            String local, String contact, String pcscf) {
        this.contact = contact;
        this.signaling = signaling;
        this.media = media;
        this.registration = registration;
        this.local = local;
        this.pcscf = pcscf;
    }

    public synchronized void setSecurityVerify(String value) {
        if (value == null || value.isEmpty() || value.length() > 1024
                || value.indexOf(13) >= 0 || value.indexOf(10) >= 0)
            throw new IllegalArgumentException("Invalid negotiated SIP security header");
        securityVerify = value;
    }

    public synchronized void updateRegistrationTransport(String endpoint, String security) {
        setSecurityVerify(security);
        local = endpoint;
    }

    @Override public synchronized QuarkImsOutgoingCallChannel.Snapshot snapshot() {
        return new QuarkImsOutgoingCallChannel.Snapshot(
                signaling.ready() && registration.canOriginateVia(pcscf), media.ready(), id, state);
    }

    @Override public synchronized long start(String number) {
        if ((state != State.IDLE && state != State.ENDED && state != State.FAILED)
                || !snapshot().ready() || !QuarkImsOutgoingCallChannel.validDestination(number)) return 0;
        callId = token();
        peerTo = null;
        peerContact = null;
        dialogRoutes = null;
        invitedLocalTo = null;
        earlyAnswer = null;
        earlyAnswerTag = null;
        localSequence = 1;
        lastRseq = 0;
        provisional = false;
        cancelRequested = false;
        cancelSent = false;
        localByeSent = false;
        try {
            invite = QuarkImsSipOrigination.invite(registration, number, local, contact, pcscf,
                    callId, token(), token(), media.prepareOffer());
            if (securityVerify != null) {
                int bodyStart = invite.indexOf("\r\n\r\n");
                invite = invite.substring(0, bodyStart + 2) + securityFields()
                        + invite.substring(bodyStart + 2);
            }
            signaling.send(invite);
            long now = System.nanoTime() / 1_000_000L;
            inviteRetryMs = SIP_T1_MS;
            nextInviteMs = now + inviteRetryMs;
            inviteDeadlineMs = now + INVITE_TIMEOUT_MS;
            System.out.println("IMS_MO_INVITE_SENT=1");
            id++;
            state = State.DIALING;
            return id;
        } catch (IOException | IllegalArgumentException failure) {
            media.stop();
            return 0;
        }
    }

    @Override public synchronized boolean end(long expectedId) {
        if (expectedId <= 0 || expectedId != id) return false;
        if (invitedLocalTo != null && state == State.INCOMING) {
            if (waitingAck) {
                cancelRequested = true;
                return true;
            }
            try {
                sendIncomingFinal("486 Busy Here", "");
                finish(State.ENDED);
                return true;
            } catch (IOException unavailable) {
                finish(State.FAILED);
                return false;
            }
        }
        try {
            if (state == State.DIALING || state == State.RINGING) {
                cancelRequested = true;
                if (provisional && !cancelSent) sendCancel();
                return true;
            }
            if (state == State.ACTIVE && !localByeSent) {
                sendBye();
                media.stop();
                return true;
            }
            return localByeSent || cancelSent;
        } catch (IOException unavailable) {
            finish(State.FAILED);
            return false;
        }
    }

    public synchronized void receive(String message) {
        receive(message, false);
    }

    public synchronized void receive(String message, boolean serverLeg) {
        if (message == null || message.length() > 24_576) return;
        String[] sections = message.split("\\r\\n\\r\\n", 2);
        String head = sections[0].replaceAll("\\r\\n[ \\t]+", " ");
        String first = firstLine(head);
        String cseq = header(head, "CSeq");
        if (cseq == null) {
            if (serverLeg && first.startsWith("INVITE ")) incomingDiagnostic("CSEQ_MISSING");
            return;
        }
        if (first.startsWith("BYE ")) {
            receiveRemoteBye(head, cseq, serverLeg);
            return;
        }
        if (serverLeg && !first.startsWith("SIP/2.0 ")) {
            receivePeerRequest(head, first, cseq, sections);
            return;
        }
        if (invite == null || !callId.equals(header(head, "Call-ID"))) return;
        try {
            Matcher statusLine = STATUS.matcher(first);
            if (!statusLine.matches()) return;
            int status = Integer.parseInt(statusLine.group(1));
            if (pendingBye != null && cseq.equals(localSequence + " BYE")
                    && tag(header(pendingBye, "From")).equals(tag(header(head, "From")))
                    && tag(peerTo).equals(tag(header(head, "To")))) {
                if (!sameViaBranch(header(pendingBye, "Via"), header(head, "Via"))) {
                    System.out.println("IMS_CALL_BYE_UNMATCHED_BRANCH=1");
                    return;
                }
                if (status >= 200) {
                    System.out.println("IMS_CALL_BYE_MATCHED_BRANCH=1");
                    System.out.println("IMS_CALL_LOCAL_BYE_RESPONSE=" + status);
                    finish(status < 300 ? State.ENDED : State.FAILED);
                }
                return;
            }
            if (!cseq.equals("1 INVITE")
                    || !sameViaBranch(header(invite, "Via"), header(head, "Via"))) return;
            if (state == State.DIALING || state == State.RINGING)
                System.out.println("IMS_MO_INVITE_RESPONSE=" + status);
            if (state == State.ACTIVE || localByeSent) {
                if (status >= 200 && status < 300 && peerTo != null
                        && tag(peerTo).equals(tag(header(head, "To")))) sendSuccessAck();
                return;
            }
            if (state != State.DIALING && state != State.RINGING) return;
            if (status < 200) {
                if (!provisional && !cancelRequested) inviteDeadlineMs = 0;
                provisional = true;
                if (cancelRequested) {
                    if (!cancelSent) sendCancel();
                    return;
                }
                if (status == 180 || status == 183) state = State.RINGING;
                String provisionalSdp = sdpBody(head, sections);
                if (provisionalSdp != null && !tag(header(head, "To")).isEmpty()) {
                    earlyAnswer = provisionalSdp;
                    earlyAnswerTag = tag(header(head, "To"));
                    System.out.println("IMS_MO_SDP_PROVISIONAL=1");
                }
                String required = header(head, "Require");
                if (required != null && required.matches("(?i).*(?:^|[, ])100rel(?:$|[, ]).*"))
                    sendPrack(head, status);
                return;
            }
            if (status >= 300) {
                if (header(head, "To") != null) {
                    signaling.send(transactionRequest("ACK", header(head, "To")));
                }
                finish(cancelRequested ? State.ENDED : State.FAILED);
                return;
            }

            inviteDeadlineMs = 0;
            saveDialog(head);
            sendSuccessAck();
            if (cancelRequested) {
                sendBye();
                return;
            }
            media.setCallId(id);
            String answer = sdpBody(head, sections);
            boolean earlyTagMatches = earlyAnswerTag != null && earlyAnswerTag.equals(tag(peerTo));
            String bodyType = mediaType(contentHeader(head, "Content-Type", "c"));
            if (answer == null && earlyAnswer != null && earlyTagMatches
                    && !"application/sdp".equals(bodyType)
                    && !bodyType.startsWith("multipart/") && validContentLength(head, sections)) {
                answer = earlyAnswer;
                System.out.println("IMS_MO_MEDIA_ANSWER=PROVISIONAL");
            } else {
                System.out.println("IMS_MO_MEDIA_ANSWER=" + (answer != null ? "FINAL" : "MISSING"));
            }
            if (answer == null) {
                System.out.println("IMS_MO_SDP_FINAL_DETAIL EARLY_TAG=" + (earlyTagMatches ? 1 : 0)
                        + " LENGTH_OK=" + (validContentLength(head, sections) ? 1 : 0)
                        + " TYPE=" + (bodyType.isEmpty() ? "NONE" : "application/sdp".equals(bodyType) ? "SDP"
                                : bodyType.startsWith("multipart/") ? "MULTIPART" : "OTHER"));
            }
            try {
                if (answer == null || !media.start(answer))
                    throw new IOException("Unusable IMS media answer");
            } catch (IOException | IllegalArgumentException badMedia) {
                if (answer != null) {
                    System.out.println("IMS_MO_MEDIA_REJECTED=1");
                    System.out.println("IMS_CALL_OFFER_IP4=" + (answer.contains("c=IN IP4 ") ? 1 : 0)
                            + " IP6=" + (answer.contains("c=IN IP6 ") ? 1 : 0)
                            + " AMR=" + (answer.contains(" AMR/") || answer.contains(" AMR-WB/") ? 1 : 0)
                            + " OCTET=" + (answer.contains("octet-align=1") ? 1 : 0)
                            + " QOS=" + (answer.contains("a=des:qos ") ? 1 : 0));
                }
                sendBye();
                finish(State.FAILED);
                return;
            }
            state = State.ACTIVE;
        } catch (IOException | IllegalArgumentException failure) {
            finish(State.FAILED);
        }
    }


    @Override public synchronized boolean accept(long expectedId) {
        if (id != expectedId || state != State.INCOMING) return false;
        if (accepted) return true;
        accepted = true;
        try {
            if (!tryingReliable) acceptIncoming();
            return true;
        } catch (IOException failure) {
            finish(State.FAILED);
            return false;
        }
    }

    @Override public synchronized String callerId(long expectedId) {
        return id == expectedId && state == State.INCOMING ? incomingCallerId : null;
    }

    private void acceptIncoming() throws IOException {
        sendIncomingFinal("200 OK", incomingAnswer);
        waitingAck = true;
        armIncomingTimer(32000);
    }

    private void receiveRemoteBye(String request, String cseq, boolean serverLeg) {
        boolean sameId = callId != null && callId.equals(header(request, "Call-ID"));
        String remoteTag = tag(peerTo);
        String localTag = tag(invitedLocalTo != null ? invitedLocalTo
                : invite == null ? null : header(invite, "From"));
        boolean sameTags = !remoteTag.isEmpty() && !localTag.isEmpty()
                && remoteTag.equals(tag(header(request, "From")))
                && localTag.equals(tag(header(request, "To")));
        if (!sameId || !sameTags || !cseq.matches("[0-9]{1,9} BYE")
                || header(request, "Via") == null
                || !(state == State.ACTIVE || state == State.ENDED)) {
            android.util.Log.i("QuarkImsMedia", "IMS_REMOTE_BYE_MATCH id=" + (sameId ? 1 : 0)
                    + " tags=" + (sameTags ? 1 : 0) + " state=" + state.name());
            return;
        }
        boolean acknowledged = false;
        try {
            acknowledgeBye(request, serverLeg);
            acknowledged = true;
        } catch (IOException unavailable) {
            // A confirmed remote hangup still ends the local call.
        } finally {
            System.out.println("IMS_CALL_REMOTE_BYE=1");
            android.util.Log.i("QuarkImsMedia", "IMS_REMOTE_BYE_ACK=" + (acknowledged ? 1 : 0));
            finish(State.ENDED);
        }
    }

    private void receivePeerRequest(String head, String first, String cseq, String[] sections) {
        String peerId = header(head, "Call-ID");
        String from = header(head, "From");
        String to = header(head, "To");
        String via = header(head, "Via");
        if (peerId == null || tag(from).isEmpty() || to == null || via == null) {
            if (first.startsWith("INVITE ")) incomingDiagnostic("HEADERS_INCOMPLETE");
            return;
        }
        if (first.startsWith("INVITE ") && !cseq.matches("[0-9]{1,9} INVITE")) {
            incomingDiagnostic("CSEQ_INVALID");
            return;
        }
        boolean sameCall = invitedLocalTo != null && peerId.equals(callId)
                && tag(peerTo).equals(tag(from));
        try {
            if (first.startsWith("INVITE ") && cseq.matches("[0-9]{1,9} INVITE")) {
                receiveIncomingInvite(head, cseq, sections, from, to, via, sameCall);
            } else if (sameCall && first.startsWith("CANCEL ")
                    && cseq.equals(incomingSequence + " CANCEL") && via.equals(incomingBranch)) {
                if (state == State.INCOMING && !waitingAck) {
                    reply(head, invitedLocalTo, "200 OK", "", "");
                    sendIncomingFinal("487 Request Terminated", "");
                    finish(State.ENDED);
                } else if (state == State.ENDED && incomingReply.startsWith("SIP/2.0 487 ")) {
                    reply(head, invitedLocalTo, "200 OK", "", "");
                } else {
                    reply(head, invitedLocalTo, "481 Call/Transaction Does Not Exist", "", "");
                }
            } else if (sameCall && tag(invitedLocalTo).equals(tag(to))) {
                if (first.startsWith("PRACK ") && cseq.matches("[0-9]{1,9} PRACK")
                        && ("1 " + incomingSequence + " INVITE").equals(header(head, "RAck"))
                        && state == State.INCOMING) {
                    reply(head, invitedLocalTo, "200 OK", "", "");
                    if (tryingReliable) {
                        tryingReliable = false;
                        if (accepted) acceptIncoming();
                        else armIncomingTimer(60000);
                    }
                } else if (first.startsWith("ACK ") && cseq.equals(incomingSequence + " ACK")
                        && state == State.INCOMING && waitingAck) {
                    waitingAck = false;
                    boolean mediaStarted = false;
                    if (!cancelRequested) {
                        try {
                            media.setCallId(id);
                            mediaStarted = media.startIncoming();
                        } catch (IOException | RuntimeException unavailable) {
                            // Close the confirmed SIP dialog even if audio setup fails.
                        }
                    }
                    if (mediaStarted) {
                        state = State.ACTIVE;
                    } else {
                        sendBye();
                        finish(cancelRequested ? State.ENDED : State.FAILED);
                    }
                }
            }
        } catch (IOException | IllegalArgumentException failure) {
            if (sameCall) finish(State.FAILED);
        }
    }

    private void receiveIncomingInvite(String head, String cseq, String[] sections, String from,
            String to, String via, boolean sameCall) throws IOException {
        if (sameCall && cseq.equals(incomingSequence + " INVITE") && via.equals(incomingBranch)) {
            signaling.reply(incomingReply);
            return;
        }
        if (!tag(to).isEmpty()) {
            reply(head, to, sameCall ? "488 Not Acceptable Here" : "481 Call/Transaction Does Not Exist", "", "");
            return;
        }
        String localTo = to + ";tag=" + token();
        if (state == State.INCOMING || state == State.DIALING || state == State.RINGING || state == State.ACTIVE) {
            reply(head, localTo, "486 Busy Here", "", "");
            return;
        }
        String require = header(head, "Require");
        if (require != null) {
            for (String option : require.split(",")) {
                if (!"100rel".equalsIgnoreCase(option.trim())) {
                    incomingDiagnostic("precondition".equalsIgnoreCase(option.trim())
                            ? "REQUIRE_PRECONDITION" : "REQUIRE_UNSUPPORTED");
                    reply(head, localTo, "420 Bad Extension", "", "Unsupported: " + option.trim() + "\r\n");
                    return;
                }
            }
        }
        Matcher contactUri = CONTACT.matcher(String.valueOf(header(head, "Contact")));
        String offer = sdpBody(head, sections);
        if (!media.canAnswer() || !media.ready() || !contactUri.find() || offer == null) {
            String reason = !media.canAnswer() || !media.ready() ? "MEDIA_UNAVAILABLE"
                    : !contactUri.reset().find() ? "CONTACT_UNSUPPORTED" : "SDP_ENVELOPE";
            incomingDiagnostic(reason);
            reply(head, localTo, "488 Not Acceptable Here", "", "");
            return;
        }
        String offerAnswer;
        try {
            offerAnswer = media.prepareAnswer(offer);
        } catch (IOException | IllegalArgumentException badOffer) {
            incomingDiagnostic(badOffer instanceof IOException ? "MEDIA_IO" : "SDP_NEGOTIATION");
            System.out.println("IMS_CALL_OFFER_IP4=" + (offer.contains("c=IN IP4 ") ? 1 : 0)
                    + " IP6=" + (offer.contains("c=IN IP6 ") ? 1 : 0)
                    + " AMR=" + (offer.contains(" AMR/") || offer.contains(" AMR-WB/") ? 1 : 0)
                    + " OCTET=" + (offer.contains("octet-align=1") ? 1 : 0)
                    + " QOS=" + (offer.contains("a=des:qos ") ? 1 : 0));
            reply(head, localTo, "488 Not Acceptable Here", "", "");
            return;
        }
        tryingReliable = require != null;
        accepted = false;
        waitingAck = false;
        cancelRequested = false;
        localByeSent = false;
        localSequence = 0;
        invite = head;
        invitedLocalTo = localTo;
        incomingBranch = via;
        incomingSequence = cseq.split(" ")[0];
        incomingCallerId = incomingCaller(head);
        incomingAnswer = offerAnswer;
        peerContact = contactUri.group(1);
        peerTo = from;
        callId = header(head, "Call-ID");
        dialogRoutes = recordRoutes(head);
        id = id == Long.MAX_VALUE ? 1 : id + 1;
        String reliable = tryingReliable ? "Require: 100rel\r\nRSeq: 1\r\n" : "";
        incomingReply = response(head, localTo, "180 Ringing", "", contactHeader() + reliable);
        try {
            signaling.reply(incomingReply);
        } catch (IOException failure) {
            finish(State.FAILED);
            throw failure;
        }
        state = State.INCOMING;
        armIncomingTimer(tryingReliable ? 32000 : 60000);
    }

    static String incomingCaller(String head) {
        for (String privacy : headers(head, "Privacy")) {
            if (Pattern.compile("(?i)(?:^|[;,\\s])(?:id|user|header)(?:$|[;,\\s])")
                    .matcher(privacy).find()) return null;
        }
        String from = header(head, "From");
        if (from == null || Pattern.compile("(?i)sips?:anonymous@").matcher(from).find()) return null;
        for (String asserted : headers(head, "P-Asserted-Identity")) {
            String candidate = telephoneUri(asserted);
            if (candidate != null) return candidate;
        }
        return telephoneUri(from);
    }

    private static String telephoneUri(String address) {
        int begin = address.indexOf('<');
        if (begin >= 0) {
            int end = address.indexOf('>', begin + 1);
            if (end < 0) return null;
            address = address.substring(begin + 1, end);
        }
        Matcher matcher = Pattern.compile("(?i)^(?:tel:|(sips?:))(\\+[1-9][0-9]{7,14})(?=$|[;@])")
                .matcher(address.trim());
        if (!matcher.find()) return null;
        String candidate = matcher.group(2);
        if (matcher.group(1) != null && (matcher.end() >= address.trim().length()
                || address.trim().charAt(matcher.end()) != '@'))
            return null;
        return QuarkImsOutgoingCallChannel.validDestination(candidate) ? candidate : null;
    }

    private static void incomingDiagnostic(String reason) {
        System.out.println("IMS_CALL_INVITE_REJECT=" + reason);
    }

    private void sendIncomingFinal(String status, String sdp) throws IOException {
        incomingReply = response(invite, invitedLocalTo, status, sdp,
                sdp.isEmpty() ? "" : contactHeader());
        signaling.reply(incomingReply);
    }

    private String contactHeader() {
        return "Contact: <sip:" + contact + ">;audio\r\n";
    }

    private void reply(String head, String to, String status, String body, String extra) throws IOException {
        signaling.reply(response(head, to, status, body, extra));
    }

    private static String response(String request, String to, String status, String body, String extra) {
        StringBuilder reply = new StringBuilder("SIP/2.0 ").append(status).append("\r\n");
        for (String field : headers(request, "Via")) reply.append("Via: ").append(field).append("\r\n");
        for (String field : headers(request, "Record-Route"))
            reply.append("Record-Route: ").append(field).append("\r\n");
        reply.append("From: ").append(header(request, "From")).append("\r\nTo: ").append(to);
        reply.append("\r\nCall-ID: ").append(header(request, "Call-ID"));
        reply.append("\r\nCSeq: ").append(header(request, "CSeq")).append("\r\n").append(extra);
        if (!body.isEmpty()) reply.append("Content-Type: application/sdp\r\n");
        return reply.append("Content-Length: ").append(body.getBytes(StandardCharsets.US_ASCII).length)
                .append("\r\n\r\n").append(body).toString();
    }

    private static String contentHeader(String head, String name, String compact) {
        String value = header(head, name);
        return value == null ? header(head, compact) : value;
    }

    private static String mediaType(String value) {
        return value == null ? "" : value.split(";", 2)[0].trim()
                .toLowerCase(java.util.Locale.ROOT);
    }

    private static boolean validContentLength(String head, String[] sections) {
        String length = contentHeader(head, "Content-Length", "l");
        int actual = sections.length == 2 ? sections[1].length() : 0;
        if (length == null) return true; // A UDP datagram also delimits the message.
        return length.matches("[0-9]{1,5}") && Integer.parseInt(length) == actual;
    }

    static String sdpBody(String head, String[] sections) {
        if (sections.length != 2 || !validContentLength(head, sections)) return null;
        String contentType = contentHeader(head, "Content-Type", "c");
        String type = mediaType(contentType);
        if ("application/sdp".equals(type)) return sections[1];
        if (!type.startsWith("multipart/")) return null;
        Matcher boundary = Pattern.compile(
                "(?i)(?:^|;)\\s*boundary\\s*=\\s*(?:\"([^\"\\r\\n]{1,70})\"|([^;\\s]{1,70}))")
                .matcher(contentType);
        if (!boundary.find()) return null;
        String value = boundary.group(1) == null ? boundary.group(2) : boundary.group(1);
        Pattern delimiter = Pattern.compile("(?m)^--" + Pattern.quote(value) + "(--)?[ \\t]*\\r?$");
        Matcher part = delimiter.matcher(sections[1]);
        int start = -1;
        while (part.find()) {
            if (start >= 0) {
                String entry = sections[1].substring(start, part.start());
                int first = entry.startsWith("\r\n") ? 2 : 0;
                int separator = entry.indexOf("\r\n\r\n", first);
                if (separator >= 0 && "application/sdp".equals(mediaType(
                        contentHeader(entry.substring(first, separator), "Content-Type", "c")))) {
                    String body = entry.substring(separator + 4);
                    return body.startsWith("v=0\r\n") ? body : null;
                }
            }
            if (part.group(1) != null) break;
            start = part.end();
        }
        return null;
    }

    private void armIncomingTimer(long timeoutMs) {
        long now = System.nanoTime() / 1_000_000L;
        incomingDeadline = now + timeoutMs;
        retryMs = 500;
        nextReply = now + retryMs;
    }

    public synchronized void tick() {
        long now = System.nanoTime() / 1_000_000L;
        try {
            if (pendingBye != null) {
                if (now >= byeDeadlineMs) {
                    System.out.println("IMS_CALL_LOCAL_BYE_TIMEOUT=1");
                    finish(State.FAILED);
                } else if (now >= nextByeMs) {
                    signaling.send(pendingBye);
                    byeRetryMs = Math.min(4000, byeRetryMs * 2);
                    nextByeMs = now + byeRetryMs;
                }
                return;
            }
            if (state == State.DIALING || state == State.RINGING) {
                tickOutgoingInvite(now);
                return;
            }
            if (state != State.INCOMING) return;
            if (now >= incomingDeadline) {
                if (!waitingAck) sendIncomingFinal("480 Temporarily Unavailable", "");
                finish(State.FAILED);
            } else if ((tryingReliable || waitingAck) && now >= nextReply) {
                signaling.reply(incomingReply);
                retryMs = Math.min(4000, retryMs * 2);
                nextReply = now + retryMs;
            }
        } catch (IOException unavailable) {
            finish(State.FAILED);
        }
    }

    private void tickOutgoingInvite(long now) throws IOException {
        if (inviteDeadlineMs == 0) return;
        if (now >= inviteDeadlineMs) {
            System.out.println(cancelRequested ? "IMS_MO_CANCEL_TIMEOUT=1" : "IMS_MO_INVITE_TIMEOUT=1");
            finish(cancelRequested ? State.ENDED : State.FAILED);
        } else if (!provisional && !cancelRequested && now >= nextInviteMs) {
            // Preserve the branch, CSeq, body and IPsec selectors of the original transaction.
            signaling.send(invite);
            System.out.println("IMS_MO_INVITE_RETRANSMIT=1");
            inviteRetryMs *= 2;
            nextInviteMs = now + inviteRetryMs;
        }
    }

    public synchronized void onTransportLost() {
        if (state != State.IDLE && state != State.ENDED && state != State.FAILED) finish(State.FAILED);
    }

    private void sendPrack(String response, int status) throws IOException {
        if (status == 100) return;
        String rseq = header(response, "RSeq");
        if (rseq == null || !rseq.matches("[0-9]{1,9}")) throw new IOException("Invalid RSeq");
        int next = Integer.parseInt(rseq);
        if (next <= lastRseq) return;
        saveDialog(response);
        signaling.send(dialogRequest("PRACK", ++localSequence, "RAck: " + next + " 1 INVITE\r\n"));
        lastRseq = next;
    }

    private void saveDialog(String response) throws IOException {
        String to = header(response, "To");
        String remote = header(response, "Contact");
        if (tag(to).isEmpty() || remote == null) throw new IOException("Incomplete IMS dialog");
        Matcher contact = CONTACT.matcher(remote);
        if (!contact.find()) throw new IOException("Invalid IMS contact");
        if (peerTo != null && !tag(peerTo).equals(tag(to))) throw new IOException("Forked IMS dialog");
        peerTo = to;
        peerContact = contact.group(1);
        List<String> record = recordRoutes(response);
        Collections.reverse(record);
        dialogRoutes = record;
    }

    private void sendSuccessAck() throws IOException {
        signaling.send(dialogRequest("ACK", 1, ""));
    }

    private void sendCancel() throws IOException {
        signaling.send(transactionRequest("CANCEL", header(invite, "To")));
        cancelSent = true;
        inviteDeadlineMs = System.nanoTime() / 1_000_000L + INVITE_TIMEOUT_MS;
    }

    private String securityFields() {
        return securityVerify == null ? "" : "Security-Verify: " + securityVerify
                + "\r\nRequire: sec-agree\r\nProxy-Require: sec-agree\r\n";
    }

    private void sendBye() throws IOException {
        String request = dialogRequest("BYE", ++localSequence, securityFields());
        System.out.println("IMS_CALL_BYE_SECURITY_VERIFY=" + (securityVerify != null ? 1 : 0));
        signaling.send(request);
        localByeSent = true;
        pendingBye = request;
        long now = System.nanoTime() / 1_000_000L;
        byeRetryMs = 500;
        nextByeMs = now + byeRetryMs;
        byeDeadlineMs = now + 32000;
        System.out.println("IMS_CALL_LOCAL_BYE_SENT=1");
    }

    private String transactionRequest(String method, String to) {
        String request = firstLine(invite).split(" ")[1];
        return method + " " + request + " SIP/2.0\r\nVia: " + header(invite, "Via") + "\r\n"
                + routeFields(headers(invite, "Route")) + common(to, 1, method) + "Content-Length: 0\r\n\r\n";
    }

    private String dialogRequest(String method, int sequence, String extra) {
        String requestUri = peerContact;
        List<String> routes = dialogRoutes;
        if (!routes.isEmpty()) {
            Matcher top = CONTACT.matcher(routes.get(0));
            if (top.find() && !Pattern.compile("(?i);lr(?:[;=?]|$)").matcher(top.group(1)).find()) {
                requestUri = top.group(1);
                routes = new ArrayList<>(routes.subList(1, routes.size()));
                routes.add("<" + peerContact + ">");
            }
        }
        if ("BYE".equals(method)) System.out.println("IMS_BYE_ROUTE_HOPS=" + routes.size());
        return method + " " + requestUri + " SIP/2.0\r\nVia: SIP/2.0/UDP " + local
                + ";branch=z9hG4bK" + token() + ";rport\r\n" + routeFields(routes)
                + common(peerTo, sequence, method) + extra + "Content-Length: 0\r\n\r\n";
    }

    private void acknowledgeBye(String request, boolean serverLeg) throws IOException {
        StringBuilder response = new StringBuilder("SIP/2.0 200 OK\r\n");
        for (String via : headers(request, "Via")) response.append("Via: ").append(via).append("\r\n");
        for (String field : new String[]{"From", "To", "Call-ID", "CSeq"})
            response.append(field).append(": ").append(header(request, field)).append("\r\n");
        String message = response.append("Content-Length: 0\r\n\r\n").toString();
        if (serverLeg) signaling.reply(message);
        else signaling.send(message);
    }

    private String common(String to, int sequence, String method) {
        return "Max-Forwards: 70\r\nFrom: " + (invitedLocalTo == null ? header(invite, "From") : invitedLocalTo) + "\r\nTo: " + to
                + "\r\nCall-ID: " + callId + "\r\nCSeq: " + sequence + " " + method + "\r\n";
    }

    private static List<String> recordRoutes(String message) {
        List<String> routes = new ArrayList<>();
        for (String line : headers(message, "Record-Route")) {
            Matcher uri = CONTACT.matcher(line);
            while (uri.find()) routes.add("<" + uri.group(1) + ">");
        }
        return routes;
    }

    private static String routeFields(List<String> routes) {
        StringBuilder result = new StringBuilder();
        for (String route : routes) result.append("Route: ").append(route).append("\r\n");
        return result.toString();
    }

    private void finish(State terminal) {
        state = terminal;
        inviteDeadlineMs = 0;
        pendingBye = null;
        incomingCallerId = null;
        media.stop();
    }

    static boolean sameViaBranch(String requestVia, String responseVia) {
        if (requestVia == null || responseVia == null) return false;
        Pattern branch = Pattern.compile("(?i)(?:^|;)\\s*branch=([^;\\s,]+)");
        Matcher request = branch.matcher(requestVia);
        Matcher response = branch.matcher(responseVia);
        return request.find() && response.find() && request.group(1).equals(response.group(1));
    }

    private static String tag(String address) {
        if (address == null) return "";
        Matcher match = Pattern.compile("(?:^|;)\\s*tag=([A-Za-z0-9._~-]+)(?:;|$)",
                Pattern.CASE_INSENSITIVE).matcher(address);
        return match.find() ? match.group(1) : "";
    }

    private static String header(String message, String name) {
        List<String> values = headers(message, name);
        return values.isEmpty() ? null : values.get(0);
    }

    private static List<String> headers(String message, String name) {
        List<String> values = new ArrayList<>();
        for (String line : message.split("\\r\\n")) {
            if (line.isEmpty()) break;
            int colon = line.indexOf(':');
            if (colon > 0 && name.equalsIgnoreCase(line.substring(0, colon)))
                values.add(line.substring(colon + 1).trim());
        }
        return values;
    }

    private static String firstLine(String message) {
        int end = message.indexOf("\r\n");
        return end < 0 ? message : message.substring(0, end);
    }

    private static String token() {
        return UUID.randomUUID().toString().replace("-", "");
    }
}
