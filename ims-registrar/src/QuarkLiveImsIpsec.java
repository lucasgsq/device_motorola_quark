import org.quark.imsdiagnostic.QuarkImsSipRenewal;
import org.quark.imsdiagnostic.QuarkImsSipOrigination;
import org.quark.imsdiagnostic.QuarkImsRegistrationFeed;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import org.quark.imsdiagnostic.QuarkImsAmrAudio;
import org.quark.imsdiagnostic.QuarkImsOutgoingCallChannel;
import org.quark.imsdiagnostic.QuarkImsSipDialog;
import java.net.InetAddress;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayDeque;
import java.util.Arrays;
import java.util.Deque;
import java.util.Locale;
import java.util.UUID;
import java.util.concurrent.TimeUnit;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

final class QuarkLiveImsIpsec implements AutoCloseable {
    private static final int LIFETIME = 85;
    private static final int CALL_TRANSPORT_LIFETIME_SECONDS = 3600;
    private static final int TEST_REFRESH_INTERVAL_SECONDS = 75;
    private final int lifetime;
    private final QuarkIwlanTunnel tunnel;
    // IWLAN_TRANSPORT_INTEGRATED

    QuarkLiveImsIpsec() {
        this(LIFETIME, null);
    }

    private QuarkLiveImsIpsec(int lifetime, QuarkIwlanTunnel tunnel) {
        this.lifetime = lifetime;
        this.tunnel = tunnel;
    }
    private final Deque<String> cleanup = new ArrayDeque<>();

    private byte[] wire(String message) {
        if (tunnel == null) return ascii(message);
        String headers = message.replaceAll("(?m)^Via: ", "v:")
                .replaceAll("(?m)^From: ", "f:")
                .replaceAll("(?m)^To: ", "t:")
                .replaceAll("(?m)^Contact: ", "m:")
                .replaceAll("(?m)^Call-ID: ", "i:")
                .replaceAll("(?m)^Supported: ", "k:")
                .replaceAll("(?m)^Content-Length: ", "l:");
        return ascii(headers);
    }

    private static byte[] ascii(String s) {
        return s.getBytes(StandardCharsets.US_ASCII);
    }

    private static String hex(byte[] data) {
        StringBuilder out = new StringBuilder(data.length * 2);
        for (byte value : data) out.append(String.format(Locale.ROOT, "%02x", value & 255));
        return out.toString();
    }

    private static String md5(byte[]... parts) throws Exception {
        MessageDigest digest = MessageDigest.getInstance("MD5");
        for (byte[] part : parts) digest.update(part);
        return hex(digest.digest());
    }

    private static String header(String[] lines, String name) {
        String value = optionalHeader(lines, name);
        if (value == null) throw new IllegalArgumentException("Required SIP header missing");
        return value;
    }

    private static String optionalHeader(String[] lines, String name) {
        for (String line : lines) {
            int split = line.indexOf(':');
            if (split > 0 && name.equalsIgnoreCase(line.substring(0, split)))
                return line.substring(split + 1).trim();
        }
        String compact;
        switch (name.toLowerCase(Locale.ROOT)) {
            case "call-id": compact = "i"; break;
            case "via": compact = "v"; break;
            case "contact": compact = "m"; break;
            default: return null;
        }
        for (String line : lines) {
            if (line.regionMatches(true, 0, compact + ":", 0, 2)) return line.substring(2).trim();
        }
        return null;
    }

    private static String parameter(String field, String name) {
        Matcher match = Pattern.compile("(?:^|[,;\\s])" + Pattern.quote(name)
                + "\\s*=\\s*(?:\"([^\"\\r\\n]*)\"|([^,;\\s]+))",
                Pattern.CASE_INSENSITIVE).matcher(field);
        if (!match.find()) {
            System.out.println("IMS_IPSEC_MISSING_PARAMETER=" + name);
            throw new IllegalArgumentException("Required SIP parameter missing");
        }
        return match.group(1) == null ? match.group(2) : match.group(1);
    }

    private static long number(String field, String name, long max) {
        long n = Long.parseLong(parameter(field, name));
        if (n < 1 || n > max) throw new IllegalArgumentException("Invalid selector");
        return n;
    }

    static int register(android.content.Context context, android.net.Network network, DatagramSocket client, DatagramSocket server, InetAddress local,
            InetAddress remote, String iface, java.util.concurrent.atomic.AtomicBoolean bearerLost, String message, String callId, String[] challenge, String username,
            String realm, String uri, int ueClientSpi, int ueServerSpi, byte[] aka,
            int requestSequence, QuarkIwlanTunnel tunnel) throws Exception {
        if (local.getClass() != remote.getClass())
            throw new IllegalArgumentException("Mismatched IMS endpoint families");
        String challengeHeader = header(challenge, "WWW-Authenticate");
        String nonce = parameter(challengeHeader, "nonce");
        String authRealm = parameter(challengeHeader, "realm");
        String algorithm = parameter(challengeHeader, "algorithm");
        boolean realmMatches = realm.equalsIgnoreCase(authRealm);
        boolean akaMd5 = "AKAv1-MD5".equalsIgnoreCase(algorithm);
        boolean nonceValid = nonce.matches("[A-Za-z0-9+/=_-]{32,256}");
        String qop = Pattern.compile("(?:^|[,;\\s])qop\\s*=", Pattern.CASE_INSENSITIVE)
                .matcher(challengeHeader).find() ? parameter(challengeHeader, "qop") : null;
        boolean qopSupported = qop == null || Arrays.asList(qop.toLowerCase(Locale.ROOT)
                .replace(" ", "").split(",")).contains("auth");
        System.out.println("IMS_IPSEC_CHALLENGE realm_matches=" + realmMatches + " akav1_md5="
                + akaMd5 + " nonce_valid=" + nonceValid + " qop_supported=" + qopSupported
                + " qop_present=" + (qop != null));
        if (!nonceValid || !realmMatches || !akaMd5 || !qopSupported)
            throw new IllegalArgumentException("Unsupported challenge");
        String securityHeader = header(challenge, "Security-Server");
        if (!securityHeader.matches("[A-Za-z0-9 .;,=\t\\x22-]{1,1024}")) {
            System.out.println("IMS_IPSEC_SECURITY_HEADER_INVALID");
            throw new IllegalArgumentException("Invalid Security-Server");
        }
        String chosen = null;
        for (String offer : securityHeader.split(",")) {
            if (!offer.trim().toLowerCase(Locale.ROOT).matches("ipsec-3gpp[ \\t]*;.*")) continue;
            if (!"esp".equals(parameter(offer, "prot"))
                    || !"trans".equals(parameter(offer, "mod"))
                    || !"hmac-sha-1-96".equals(parameter(offer, "alg"))) continue;
            String cipher = parameter(offer, "ealg");
            if ("null".equals(cipher) || "aes-cbc".equals(cipher)) {
                if (chosen == null || "aes-cbc".equals(cipher)) chosen = offer;
            }
        }
        if (chosen == null) {
            System.out.println("IMS_IPSEC_NO_COMPATIBLE_OFFER");
            throw new IllegalArgumentException("Unsupported IPsec offer");
        }
        System.out.println("IMS_IPSEC_OFFER_SELECTED=1");
        long pcClientSpi = number(chosen, "spi-c", 0xffffffffL);
        long pcServerSpi = number(chosen, "spi-s", 0xffffffffL);
        int pcClientPort = (int) number(chosen, "port-c", 65535);
        int pcServerPort = (int) number(chosen, "port-s", 65535);
        if (pcClientSpi == pcServerSpi || pcClientPort == pcServerPort)
            throw new IllegalArgumentException("Repeated IPsec selector");
        int resSize = aka[1] & 255;
        byte[] res = Arrays.copyOfRange(aka, 2, 2 + resSize);
        byte[] ck = Arrays.copyOfRange(aka, 3 + resSize, 19 + resSize);
        byte[] ik = Arrays.copyOfRange(aka, 20 + resSize, 36 + resSize);
        try {
            final String randomNonce = UUID.randomUUID().toString().replace("-", "");
            final String cnonce = tunnel == null ? randomNonce : randomNonce.substring(0, 16);
            String ha1 = md5(ascii(username + ":" + realm + ":"), res);
            String ha2 = md5(ascii("REGISTER:" + uri));
            String authorization = authorization(username, realm, nonce, uri, ha1, ha2, cnonce,
                    qop != null, "00000001");
            String[] request = message.split("\r\n");
            String via = header(request, "Via");
            String initialEndpoint = via.substring("SIP/2.0/UDP ".length(), via.indexOf(';'));
            String clientEndpoint = QuarkUsimRegister.sipHost(local) + ":" + client.getLocalPort();
            String serverEndpoint = QuarkUsimRegister.sipHost(local) + ":" + server.getLocalPort();
            StringBuilder second = new StringBuilder();
            for (String line : request) {
                if (line.startsWith("Via:")) {
                    line = "Via: SIP/2.0/UDP " + clientEndpoint + ";branch=z9hG4bK" + cnonce + ";rport";
                } else if (tunnel != null && line.startsWith("Route:")) {
                    String proxyHost = QuarkUsimRegister.sipHost(remote);
                    line = "Route: <sip:" + proxyHost + ":" + pcServerPort + ";lr>";
                } else if (line.startsWith("Contact:")) {
                    line = line.replace(initialEndpoint, serverEndpoint);
                } else if (line.startsWith("CSeq:")) {
                    line = "CSeq: " + (requestSequence + 1) + " REGISTER";
                } else if (line.startsWith("Authorization:")) {
                    line = authorization;
                } else if (line.startsWith("Content-Length:")) {
                    second.append("Security-Verify: ").append(securityHeader).append("\r\n");
                }
                second.append(line).append("\r\n");
            }
            second.append("\r\n");
            String ue = local.getHostAddress();
            String proxy = remote.getHostAddress();
            String cipher = parameter(chosen, "ealg");
            boolean callRequested = "1".equals(System.getenv("QUARK_IMS_CALL_BACKEND"))
                    && "1".equals(System.getenv("QUARK_IMS_REGISTRATION_FEED"))
                    && "1".equals(System.getenv("QUARK_IMS_REFRESH_TEST"));
            try (QuarkLiveImsIpsec ipsec = new QuarkLiveImsIpsec(
                    callRequested ? CALL_TRANSPORT_LIFETIME_SECONDS : LIFETIME, tunnel);
                    EspTrace trace = EspTrace.start(iface, ue, proxy, pcServerSpi, pcClientSpi,
                            ueClientSpi, ueServerSpi);
                    QuarkImsRegistrationFeed feed = "1".equals(System.getenv("QUARK_IMS_REGISTRATION_FEED"))
                            ? QuarkImsRegistrationFeed.open(tunnel == null ? 14 : 19) : null) {
                if (feed != null) feed.registering();
                long securityDeadline = android.os.SystemClock.elapsedRealtime() + ipsec.lifetime * 1000L;
                ipsec.install(ue, proxy, client.getLocalPort(), server.getLocalPort(), pcClientPort,
                        pcServerPort, ueClientSpi, ueServerSpi, pcClientSpi, pcServerSpi, cipher,
                        hex(ik), hex(ck));
                System.out.println("IMS_IPSEC_READY=1 ealg=" + cipher);
                client.connect(remote, pcServerPort);
                byte[] payload = ipsec.wire(second.toString());
                client.send(new DatagramPacket(payload, payload.length));
                System.out.println("REGISTER_PROTECTED_SENT=1");
                DatagramSocket[] sockets = {client, server};
                int[] expectedPorts = {pcServerPort, pcClientPort};
                String[] initial = receiveRegister(sockets, expectedPorts, remote, callId,
                        requestSequence + 1, 15);
                if (initial == null) {
                    System.out.println("SIP_PROTECTED_TIMEOUT");
                    logPacketCounts(ue, proxy, pcServerSpi, ueClientSpi, ueServerSpi);
                    return 11;
                }
                int status = Integer.parseInt(initial[0].substring(8, 11));
                System.out.println("SIP_PROTECTED_RESPONSE=" + status);
                logPacketCounts(ue, proxy, pcServerSpi, ueClientSpi, ueServerSpi);
                if (status != 200) return 10;
                QuarkImsSipOrigination.Route callRoute = QuarkImsSipOrigination.fromRegistration(initial, "sip:" + username);
                System.out.println("IMS_REGISTRATION_ORIGINATION_INPUT public_identity="
                        + callRoute.hasPublicIdentity() + " service_route_header="
                        + callRoute.hasServiceRouteHeader() + " service_route=" + callRoute.hasServiceRoute());
                if (!"1".equals(System.getenv("QUARK_IMS_REFRESH_TEST"))) return 0;
                String protectedRequest = second.toString();
                String contact = header(protectedRequest.split("\r\n"), "Contact");
                int close = contact.indexOf('>');
                if (close < 0) return 12;
                String contactUri = contact.substring(0, close + 1);
                int validFor = grantedSeconds(initial, contactUri);
                System.out.println("IMS_REGISTRATION_LEASE_PRESENT=" + (validFor > 0 ? 1 : 0));
                if (validFor >= 0 && validFor < 4) return 12;
                if (feed != null && validFor > 0) {
                    publishLease(feed, securityDeadline, validFor);
                    System.out.println("IMS_REGISTRATION_FEED_INITIAL_LEASE=1");
                }
                int wait = validFor < 0 ? 20
                        : Math.min(25, QuarkImsSipRenewal.renewalDelaySeconds(validFor));
                long renewAt = android.os.SystemClock.elapsedRealtime() + wait * 1000L;
                while (!bearerLost.get() && android.os.SystemClock.elapsedRealtime() < renewAt)
                    android.os.SystemClock.sleep(250);
                if (bearerLost.get()) return lostBearer();
                System.out.println("IMS_REGISTRATION_HOLD_SECONDS=" + wait);
                try (DatagramSocket nextClient = new DatagramSocket(null)) {
                    nextClient.bind(new java.net.InetSocketAddress(local, 0));
                    if (network != null) network.bindSocket(nextClient);
                    java.security.SecureRandom random = new java.security.SecureRandom();
                    int nextClientSpi;
                    int nextServerSpi;
                    do {
                        nextClientSpi = 65536 + random.nextInt(1000000000);
                        nextServerSpi = 1073741824 + random.nextInt(1000000000);
                    } while (nextClientSpi == ueClientSpi || nextServerSpi == ueServerSpi);
                    String nextBranch = UUID.randomUUID().toString().replace("-", "");
                    String nextAuth = authorization(username, realm, nonce, uri, ha1, ha2,
                            cnonce, qop != null, "00000002").replace(",integrity-protected=yes",
                                    ",integrity-protected=ip-assoc-yes");
                    String refresh = QuarkImsSipRenewal.nextRegister(protectedRequest, nextBranch,
                            nextAuth, requestSequence + 2, ueClientSpi, ueServerSpi, client.getLocalPort(),
                            server.getLocalPort(), nextClientSpi, nextServerSpi, nextClient.getLocalPort());
                    byte[] requestBytes = ipsec.wire(refresh);
                    String[] retryResponse;
                    if (tunnel == null) {
                        int[] before = renewalCounters(ue, proxy, pcServerSpi, ueClientSpi, ueServerSpi);
                        LteRenewal renewal = new LteRenewal(requestBytes, nextBranch, bearerLost);
                        retryResponse = receiveLteRenewal(sockets, expectedPorts, remote, callId,
                                requestSequence + 2, renewal);
                        renewal.report(retryResponse,
                                before, renewalCounters(ue, proxy, pcServerSpi, ueClientSpi, ueServerSpi));
                    } else {
                        client.send(new DatagramPacket(requestBytes, requestBytes.length));
                        System.out.println("IMS_REGISTRATION_FRESH_OFFER_SENT=1");
                        retryResponse = receiveRegister(sockets, expectedPorts, remote, callId,
                                requestSequence + 2, 12);
                    }
                    if (bearerLost.get()) return lostBearer();
                    if (retryResponse == null) {
                        System.out.println("IMS_REGISTRATION_FRESH_OFFER_TIMEOUT=1");
                        return 13;
                    }
                    int retryStatus = logRenewalResponse(retryResponse, "fresh_offer");
                    if (retryStatus != 200) return 14;
                    int granted = acceptRefresh(retryResponse, contactUri);
                    boolean callBackend = callRequested && granted > 0;
                    String pcscf = QuarkUsimRegister.sipHost(remote) + ":5060";
                    if (granted > 0 && (callBackend || "1".equals(System.getenv("QUARK_IMS_OPTIONS_TEST")))) {
                        callRoute = probeOptions(callRoute, realm, serverEndpoint,
                                pcscf, sockets, expectedPorts, remote);
                    }
                    if (feed != null && granted > 0) {
                        publishLease(feed, securityDeadline, granted);
                        System.out.println("IMS_REGISTRATION_FEED_RENEWED_LEASE=1");
                        if (callBackend && callRoute.canOriginateVia(pcscf)) {
                            try (RegistrationRefresh refreshLoop = new RegistrationRefresh(
                                    network, local, server, feed, granted, protectedRequest,
                                    contactUri, callId, requestSequence + 2, username, realm, uri,
                                    new Transport(client, pcClientPort, pcServerPort, ueClientSpi,
                                            ueServerSpi, securityHeader, securityDeadline, ipsec),
                                    new RegisterAuthorization() {
                                        @Override public String forCount(String count) throws Exception {
                                            return authorization(username, realm, nonce, uri, ha1, ha2,
                                                    cnonce, qop != null, count).replace(
                                                            ",integrity-protected=yes",
                                                            ",integrity-protected=ip-assoc-yes");
                                        }
                                    })) {
                                if (serveCalls(context, network, local, remote, clientEndpoint,
                                        serverEndpoint, pcscf, callRoute, refreshLoop, bearerLost)) return 22;
                            }
                        } else {
                            android.os.SystemClock.sleep(20000);
                        }
                        System.out.println("IMS_REGISTRATION_FEED_HOLD_COMPLETE=1");
                    }
                    return bearerLost.get() ? lostBearer() : granted == 0 ? 12 : 0;
                }
            }
        } finally {
            Arrays.fill(res, (byte) 0);
            Arrays.fill(ck, (byte) 0);
            Arrays.fill(ik, (byte) 0);
        }
    }

    private static int logRenewalResponse(String[] response, String variant) {
        int status = Integer.parseInt(response[0].substring(8, 11));
        String warning = optionalHeader(response, "Warning");
        System.out.println("IMS_REGISTRATION_REFRESH_RESPONSE=" + status + " variant=" + variant);
        System.out.println("IMS_REGISTRATION_REFRESH_HEADERS retry_after="
                + (optionalHeader(response, "Retry-After") != null)
                + " new_challenge=" + (optionalHeader(response, "WWW-Authenticate") != null)
                + " warning=" + (warning != null));
        if (warning != null) {
            Matcher code = Pattern.compile("^([0-9]{3})(?: |$)").matcher(warning);
            System.out.println("IMS_REGISTRATION_WARNING code="
                    + (code.find() ? code.group(1) : "unknown") + " category=" + warningCategory(warning));
        }
        return status;
    }

    private static String warningCategory(String warning) {
        if (warning == null) return "absent";
        int start = warning.indexOf('"');
        int end = warning.lastIndexOf('"');
        if (start < 0 || end <= start) return "unclassified";
        String reason = warning.substring(start + 1, end).toLowerCase(Locale.ROOT);
        if (reason.contains("hmr deny") || reason.contains("not allowed")
                || reason.contains("prohibited") || reason.contains("policy deny")) return "policy_denied";
        if (reason.contains("rate limit") || reason.contains("too many request")) return "rate_limited";
        if (reason.contains("cseq") || reason.contains("out of order")) return "sequence";
        if (reason.contains("security-client") || reason.contains("security-verify")
                || reason.contains("security association") || reason.contains("spi")
                || reason.contains("ipsec")) return "ipsec_parameters";
        if (reason.contains("digest") || reason.contains("authenticat")) return "authentication";
        if (reason.contains("expir") || reason.contains("interval too")) return "expiry";
        if (reason.contains("contact") || reason.contains("binding")) return "contact_binding";
        if (reason.contains("routing") || reason.contains("next hop") || reason.contains("no route"))
            return "routing";
        if (reason.contains("server internal error")) return "generic_server_error";
        return "unclassified";
    }

    private static int acceptRefresh(String[] response, String contactUri) {
        int renewalFor = grantedSeconds(response, contactUri);
        System.out.println("IMS_REGISTRATION_LEASE_RENEWED="
                + (renewalFor > 0 ? "confirmed" : renewalFor == 0 ? "zero" : "expiry_unverified"));
        return renewalFor;
    }

    private static void publishLease(QuarkImsRegistrationFeed feed, long securityDeadline, int granted) {
        long expiresAt = Math.min(securityDeadline,
                android.os.SystemClock.elapsedRealtime() + granted * 1000L);
        feed.updateVerifiedLease(expiresAt);
    }

    static String resynchronizationAuthorization(String username, String realm, String uri,
            String[] challenge, byte[] reply, String branch) throws Exception {
        String header = header(challenge, "WWW-Authenticate");
        String nonce = parameter(header, "nonce");
        if (!realm.equalsIgnoreCase(parameter(header, "realm"))
                || !"AKAv1-MD5".equalsIgnoreCase(parameter(header, "algorithm"))
                || !nonce.matches("[A-Za-z0-9+/=_-]{32,256}")
                || reply.length != 16 || (reply[0] & 255) != 0xdc || (reply[1] & 255) != 14) {
            throw new IllegalArgumentException("Unsupported resynchronization challenge");
        }
        boolean hasQop = Pattern.compile("(?:^|[,;\\s])qop\\s*=", Pattern.CASE_INSENSITIVE)
                .matcher(header).find();
        if (hasQop && !Arrays.asList(parameter(header, "qop").toLowerCase(Locale.ROOT)
                .replace(" ", "").split(",")).contains("auth")) {
            throw new IllegalArgumentException("Unsupported resynchronization qop");
        }
        byte[] auts = Arrays.copyOfRange(reply, 2, 16);
        try {
            String digest = authorization(username, realm, nonce, uri,
                    md5(ascii(username + ":" + realm + ":")), md5(ascii("REGISTER:" + uri)),
                    branch, hasQop, "00000001");
            return digest.replace(",integrity-protected=yes", ",integrity-protected=no")
                    + ",auts=\"" + android.util.Base64.encodeToString(auts, android.util.Base64.NO_WRAP) + "\"";
        } finally {
            Arrays.fill(auts, (byte) 0);
        }
    }

    private static String authorization(String username, String realm, String nonce, String uri,
            String ha1, String ha2, String cnonce, boolean useQop, String nonceCount) throws Exception {
        String digest = md5(ascii(useQop ? ha1 + ":" + nonce + ":" + nonceCount + ":"
                + cnonce + ":auth:" + ha2 : ha1 + ":" + nonce + ":" + ha2));
        char quote = '"';
        return "Authorization: Digest username=" + quote + username + quote
                + ",realm=" + quote + realm + quote + ",nonce=" + quote + nonce + quote
                + ",uri=" + quote + uri + quote + ",response=" + quote + digest + quote
                + ",algorithm=AKAv1-MD5"
                + (useQop ? ",cnonce=" + quote + cnonce + quote + ",nc=" + nonceCount + ",qop=auth" : "")
                + ",integrity-protected=yes";
    }

    private static int grantedSeconds(String[] lines, String contact) {
        Pattern parameter = Pattern.compile("(?i)(?:^|;)\\s*expires\\s*=\\s*([0-9]{1,8})(?:;|,|$)");
        boolean hasContact = false;
        boolean matchedContact = false;
        int granted = -1;
        String user = contact.substring(0, contact.indexOf('@') + 1);
        for (String line : lines) {
            int fieldLength;
            if (line.regionMatches(true, 0, "Contact:", 0, 8)) fieldLength = 8;
            else if (line.regionMatches(true, 0, "m:", 0, 2)) fieldLength = 2;
            else continue;
            hasContact = true;
            int start = line.indexOf(contact, fieldLength);
            int close = start < 0 && user.length() > 5
                    ? line.indexOf('>', line.indexOf(user, fieldLength)) : start + contact.length() - 1;
            if (start < 0 && (user.length() <= 5 || !line.contains(user))) continue;
            if (close < fieldLength) continue;
            matchedContact = true;
            int end = line.indexOf(',', close + 1);
            Matcher match = parameter.matcher(line.substring(close + 1, end < 0 ? line.length() : end));
            if (match.find()) granted = Integer.parseInt(match.group(1));
        }
        String expires = optionalHeader(lines, "Expires");
        if (granted < 0 && matchedContact && expires != null && expires.matches("[0-9]{1,8}"))
            granted = Integer.parseInt(expires);
        System.out.println("IMS_REGISTRATION_LEASE_HEADERS contact_present=" + hasContact
                + " contact_matches=" + matchedContact + " expires_present=" + (expires != null));
        return granted;
    }

    private static QuarkImsSipOrigination.Route probeOptions(QuarkImsSipOrigination.Route route, String home, String local,
            String pcscf, DatagramSocket[] sockets, int[] expectedPorts, InetAddress peer)
            throws java.io.IOException {
        if (!route.hasPublicIdentity() || (route.hasServiceRouteHeader() && !route.hasServiceRoute())) {
            System.out.println("IMS_REGISTRATION_OPTIONS_ROUTE_UNAVAILABLE=1");
            return route;
        }
        String[] homeReply = exchangeOptions(route, home, local, pcscf,
                sockets, expectedPorts, peer, false);
        if (homeReply != null && homeReply[0].startsWith("SIP/2.0 480")
                && optionalHeader(homeReply, "Retry-After") == null) {
            String category = warningCategory(optionalHeader(homeReply, "Warning"));
            if (!"policy_denied".equals(category) && !"rate_limited".equals(category)) {
                String[] ownReply = exchangeOptions(route, home, local, pcscf,
                        sockets, expectedPorts, peer, true);
                if (ownReply != null && ownReply[0].matches("SIP/2[.]0 200(?: .*)?")
                        && !route.hasServiceRouteHeader()) {
                    route = route.withVerifiedPcscf(pcscf);
                    System.out.println("IMS_REGISTRATION_DIRECT_PCSCF_VERIFIED="
                            + (route.canOriginateVia(pcscf) ? 1 : 0));
                }
            }
        }
        return route;
    }

    private static int lostBearer() {
        System.out.println("IMS_BEARER_LOST=1");
        return 20;
    }

    private interface RegisterAuthorization {
        String forCount(String count) throws Exception;
    }

    private static final class Transport implements AutoCloseable {
        final DatagramSocket client;
        final int peerClientPort;
        final int peerServerPort;
        final int clientSpi;
        final int serverSpi;
        final String verify;
        final long deadline;
        final QuarkLiveImsIpsec ipsec;

        Transport(DatagramSocket client, int peerClientPort, int peerServerPort, int clientSpi,
                int serverSpi, String verify, long deadline, QuarkLiveImsIpsec ipsec) {
            this.client = client;
            this.peerClientPort = peerClientPort;
            this.peerServerPort = peerServerPort;
            this.clientSpi = clientSpi;
            this.serverSpi = serverSpi;
            this.verify = verify;
            this.deadline = deadline;
            this.ipsec = ipsec;
        }

        String endpoint(InetAddress local) {
            return QuarkUsimRegister.sipHost(local) + ":" + client.getLocalPort();
        }

        @Override public void close() {
            client.close();
            ipsec.close();
        }
    }

    /** Keeps the confirmed transport in service while authenticating a replacement. */
    private static final class RegistrationRefresh implements AutoCloseable {
        private final android.net.Network network;
        private final InetAddress local;
        private final DatagramSocket server;
        private final QuarkImsRegistrationFeed feed;
        private final String contact;
        private final String callId;
        private final String username;
        private final String realm;
        private final String uri;
        private final java.security.SecureRandom random = new java.security.SecureRandom();
        private int templateSequence;
        private String template;
        private RegisterAuthorization authenticate;
        private int nonceCount = 2;
        private int sequence;
        private int confirmed;
        private int replaced;
        private int replacementStage;
        private volatile long deadline;
        private long nextRefresh;
        private long responseDeadline;
        private long retiredAt;
        private String branch;
        private String challengeRequest;
        private int offeredClientSpi;
        private int offeredServerSpi;
        private DatagramSocket offeredClient;
        volatile Transport active;
        volatile Transport retired;
        private Transport pending;
        private RegisterAuthorization pendingAuth;

        RegistrationRefresh(android.net.Network network, InetAddress local, DatagramSocket server,
                QuarkImsRegistrationFeed feed, int grant, String template, String contact, String callId,
                int sequence, String username, String realm, String uri, Transport active,
                RegisterAuthorization authenticate) {
            this.network = network;
            this.local = local;
            this.server = server;
            this.feed = feed;
            this.template = template;
            this.contact = contact;
            this.callId = callId;
            this.username = username;
            this.realm = realm;
            this.uri = uri;
            this.sequence = sequence;
            this.active = active;
            this.authenticate = authenticate;
            templateSequence = sequence - 1;
            schedule(grant, android.os.SystemClock.elapsedRealtime());
        }

        private void schedule(int grant, long now) {
            deadline = Math.min(active.deadline, now + grant * 1000L) - 1000L;
            int interval = TEST_REFRESH_INTERVAL_SECONDS;
            if ("1".equals(System.getenv("QUARK_IMS_PRODUCTION"))) {
                long timeBeforeKeyExpiry = (active.deadline - now) / 1000L - 180;
                interval = (int) Math.max(30, Math.min(600, timeBeforeKeyExpiry));
            }
            nextRefresh = now + Math.min(interval,
                    QuarkImsSipRenewal.renewalDelaySeconds(grant)) * 1000L;
        }

        boolean ready(long now) {
            return now < deadline;
        }

        void tick(long now, boolean dialogIdle) {
            if (retired != null && (now >= retired.deadline || (now >= retiredAt && dialogIdle))) {
                Transport previous = retired;
                retired = null;
                previous.close();
            }
            if (offeredClient != null) {
                if (now < responseDeadline) return;
                discardOffer();
                nextRefresh = now + 15_000L;
                android.util.Log.i("QuarkImsBoot", "IMS_CONTINUOUS_REFRESH_TIMEOUT=1");
            }
            if (now < nextRefresh || deadline - now < 15_000L || retired != null) return;
            try {
                offeredClient = new DatagramSocket(null);
                offeredClient.bind(new java.net.InetSocketAddress(local, 0));
                if (network != null) network.bindSocket(offeredClient);
                do {
                    offeredClientSpi = 65536 + random.nextInt(1000000000);
                    offeredServerSpi = 1073741824 + random.nextInt(1000000000);
                } while (offeredClientSpi == active.clientSpi || offeredServerSpi == active.serverSpi);
                branch = UUID.randomUUID().toString().replace("-", "");
                String previous = template.replace("\r\nCSeq: " + templateSequence + " REGISTER\r\n",
                        "\r\nCSeq: " + sequence + " REGISTER\r\n");
                String auth = authenticate.forCount(String.format(Locale.ROOT, "%08x", ++nonceCount));
                challengeRequest = QuarkImsSipRenewal.nextRegister(previous, branch, auth, ++sequence,
                        active.clientSpi, active.serverSpi, active.client.getLocalPort(), server.getLocalPort(),
                        offeredClientSpi, offeredServerSpi, offeredClient.getLocalPort());
                sendRegister(active.client, challengeRequest);
                responseDeadline = now + 12_000L;
                android.util.Log.i("QuarkImsBoot", "IMS_CONTINUOUS_REFRESH_SENT=1");
            } catch (Exception error) {
                failReplacement(now);
            }
        }

        private void sendRegister(DatagramSocket client, String message) throws java.io.IOException {
            byte[] payload = active.ipsec.wire(message);
            client.send(new DatagramPacket(payload, payload.length));
        }

        private void failReplacement(long now) {
            discardOffer();
            nextRefresh = now + 30_000L;
            android.util.Log.i("QuarkImsBoot", "IMS_IPSEC_REKEY_RETRY=1");
        }

        private void beginReplacement(String[] challenge) throws Exception {
            replacementStage = 1;
            InetAddress peer = active.client.getInetAddress();
            String www = header(challenge, "WWW-Authenticate");
            String nonce = parameter(www, "nonce");
            if (!realm.equalsIgnoreCase(parameter(www, "realm"))
                    || !"AKAv1-MD5".equalsIgnoreCase(parameter(www, "algorithm")))
                throw new IllegalArgumentException("Unexpected IMS challenge");
            boolean useQop = Pattern.compile("(?i)(?:^|[,;\\s])qop\\s*=").matcher(www).find();
            if (useQop && !Arrays.asList(parameter(www, "qop").toLowerCase(Locale.ROOT)
                    .replace(" ", "").split(",")).contains("auth"))
                throw new IllegalArgumentException("Unsupported IMS challenge");
            String verify = header(challenge, "Security-Server");
            if (!verify.matches("[A-Za-z0-9 .;,=\t\\x22-]{1,1024}"))
                throw new IllegalArgumentException("Invalid Security-Server");
            String chosen = null;
            for (String offer : verify.split(",")) {
                if (!offer.trim().toLowerCase(Locale.ROOT).matches("ipsec-3gpp[ \\t]*;.*")
                        || !"esp".equals(parameter(offer, "prot"))
                        || !"trans".equals(parameter(offer, "mod"))
                        || !"hmac-sha-1-96".equals(parameter(offer, "alg"))) continue;
                String cipher = parameter(offer, "ealg");
                if ("aes-cbc".equals(cipher) || ("null".equals(cipher) && chosen == null))
                    chosen = offer;
            }
            if (chosen == null) throw new IllegalArgumentException("Missing IPsec offer");
            long pcClientSpi = number(chosen, "spi-c", 0xffffffffL);
            long pcServerSpi = number(chosen, "spi-s", 0xffffffffL);
            int pcClientPort = (int) number(chosen, "port-c", 65535);
            int pcServerPort = (int) number(chosen, "port-s", 65535);
            if (pcClientSpi == pcServerSpi || pcClientPort == active.peerClientPort
                    || pcServerPort != active.peerServerPort || pcClientPort == pcServerPort)
                throw new IllegalArgumentException("Unexpected IPsec port rollover");
            replacementStage = 2;
            byte[] aka = QuarkUsimRegister.authorizeRekey(challenge);
            if (aka == null) throw new IllegalArgumentException("USIM authentication failed");
            int length = aka[1] & 255;
            byte[] res = Arrays.copyOfRange(aka, 2, 2 + length);
            byte[] ck = Arrays.copyOfRange(aka, 3 + length, 19 + length);
            byte[] ik = Arrays.copyOfRange(aka, 20 + length, 36 + length);
            try {
                String cnonce = UUID.randomUUID().toString().replace("-", "");
                String ha1 = md5(ascii(username + ":" + realm + ":"), res);
                String ha2 = md5(ascii("REGISTER:" + uri));
                pendingAuth = new RegisterAuthorization() {
                    @Override public String forCount(String count) throws Exception {
                        return authorization(username, realm, nonce, uri, ha1, ha2, cnonce,
                                useQop, count);
                    }
                };
                QuarkLiveImsIpsec ipsec = new QuarkLiveImsIpsec(CALL_TRANSPORT_LIFETIME_SECONDS, active.ipsec.tunnel);
                long newDeadline = android.os.SystemClock.elapsedRealtime() + ipsec.lifetime * 1000L;
                pending = new Transport(offeredClient, pcClientPort, pcServerPort, offeredClientSpi,
                        offeredServerSpi, verify, newDeadline, ipsec);
                replacementStage = 3;
                ipsec.install(local.getHostAddress(), peer.getHostAddress(), offeredClient.getLocalPort(),
                        server.getLocalPort(), pcClientPort, pcServerPort, offeredClientSpi,
                        offeredServerSpi, pcClientSpi, pcServerSpi, parameter(chosen, "ealg"), hex(ik), hex(ck));
                offeredClient.connect(peer, pcServerPort);
                branch = UUID.randomUUID().toString().replace("-", "");
                String signed = pendingAuth.forCount("00000001");
                StringBuilder request = new StringBuilder();
                for (String line : challengeRequest.split("\r\n")) {
                    if (line.startsWith("Via: "))
                        line = "Via: SIP/2.0/UDP " + pending.endpoint(local) + ";branch=z9hG4bK" + branch + ";rport";
                    else if (line.startsWith("Authorization: ")) line = signed;
                    else if (line.startsWith("Security-Verify: ")) line = "Security-Verify: " + verify;
                    else if (line.startsWith("CSeq: ")) line = "CSeq: " + (sequence + 1) + " REGISTER";
                    request.append(line).append("\r\n");
                }
                ++sequence;
                challengeRequest = request.append("\r\n").toString();
                sendRegister(offeredClient, challengeRequest);
                responseDeadline = android.os.SystemClock.elapsedRealtime() + 15_000L;
                android.util.Log.i("QuarkImsBoot", "IMS_IPSEC_REKEY_PROTECTED_REGISTER=1");
            } finally {
                Arrays.fill(aka, (byte) 0);
                Arrays.fill(res, (byte) 0);
                Arrays.fill(ck, (byte) 0);
                Arrays.fill(ik, (byte) 0);
            }
        }

        boolean receive(String message, Transport leg, long now) {
            if (!message.startsWith("SIP/2.0 ")) return false;
            String[] lines = message.split("\r\n");
            String cseq = optionalHeader(lines, "CSeq");
            if (!callId.equals(optionalHeader(lines, "Call-ID"))
                    || cseq == null || !cseq.endsWith(" REGISTER")) return false;
            String via = optionalHeader(lines, "Via");
            if (offeredClient == null || leg != (pending == null ? active : pending)
                    || !cseq.equals(sequence + " REGISTER") || via == null
                    || !Pattern.compile(";branch=z9hG4bK" + branch + "(?:[;,\\s]|$)")
                            .matcher(via).find()
                    || !lines[0].matches("SIP/2[.]0 [1-6][0-9][0-9](?: .*)?")) return true;
            int status = Integer.parseInt(lines[0].substring(8, 11));
            if (status < 200) return true;
            android.util.Log.i("QuarkImsBoot", "IMS_CONTINUOUS_REFRESH_STATUS=" + status);
            if (status == 401 && pending == null) {
                try {
                    beginReplacement(lines);
                } catch (Exception error) {
                    android.util.Log.i("QuarkImsBoot", "IMS_IPSEC_REKEY_FAILURE_STAGE=" + replacementStage);
                    failReplacement(now);
                }
                return true;
            }
            if (status == 200) {
                int grant = grantedSeconds(lines, contact);
                if (grant > 0) {
                    if (pending != null) {
                        retiredAt = now + 32_000L;
                        retired = active;
                        active = pending;
                        pending = null;
                        offeredClient = null;
                        final RegisterAuthorization accepted = pendingAuth;
                        authenticate = new RegisterAuthorization() {
                            @Override public String forCount(String count) throws Exception {
                                return accepted.forCount(count).replace(",integrity-protected=yes",
                                        ",integrity-protected=ip-assoc-yes");
                            }
                        };
                        pendingAuth = null;
                        nonceCount = 1;
                        template = challengeRequest;
                        templateSequence = sequence;
                        android.util.Log.i("QuarkImsBoot", "IMS_IPSEC_REKEY_CONFIRMED=" + ++replaced);
                    }
                    discardOffer();
                    schedule(grant, now);
                    feed.updateVerifiedLease(deadline + 1000L);
                    android.util.Log.i("QuarkImsBoot", "IMS_CONTINUOUS_REFRESH_CONFIRMED=" + ++confirmed);
                    return true;
                }
                if (grant == 0) deadline = now;
            }
            if (status == 403 && pending == null) deadline = now;
            failReplacement(now);
            return true;
        }

        private void discardOffer() {
            if (pending != null) {
                pending.close();
                pending = null;
            } else if (offeredClient != null) {
                offeredClient.close();
            }
            offeredClient = null;
            pendingAuth = null;
            challengeRequest = null;
        }

        DatagramSocket[] sockets() {
            return new DatagramSocket[]{active.client, server,
                    pending == null ? null : pending.client, retired == null ? null : retired.client};
        }

        Transport leg(DatagramSocket socket, int port) {
            Transport[] transports = {active, pending, retired};
            for (Transport transport : transports) {
                if (transport == null) continue;
                if ((socket == transport.client && port == transport.peerServerPort)
                        || (socket == server && port == transport.peerClientPort)) return transport;
            }
            return null;
        }

        @Override public void close() {
            discardOffer();
            active.close();
            if (retired != null) retired.close();
        }
    }

    private static boolean idle(QuarkImsOutgoingCallChannel.State state) {
        return state == QuarkImsOutgoingCallChannel.State.IDLE
                || state == QuarkImsOutgoingCallChannel.State.ENDED
                || state == QuarkImsOutgoingCallChannel.State.FAILED;
    }

    private static boolean serveCalls(android.content.Context context, android.net.Network network,
            InetAddress local, InetAddress peer,
            String localEndpoint, String contactEndpoint, String pcscf, QuarkImsSipOrigination.Route route,
            RegistrationRefresh registration, java.util.concurrent.atomic.AtomicBoolean bearerLost)
            throws Exception {
        QuarkImsAmrAudio media = new QuarkImsAmrAudio(network, local);
        java.util.concurrent.atomic.AtomicReference<Transport> dialogTransport =
                new java.util.concurrent.atomic.AtomicReference<>(registration.active);
        QuarkImsSipDialog dialog = new QuarkImsSipDialog(new QuarkImsSipDialog.Signaling() {
            @Override public boolean ready() {
                return !bearerLost.get() && registration.ready(android.os.SystemClock.elapsedRealtime());
            }

            @Override public void send(String message) throws java.io.IOException {
                if (!ready()) throw new java.io.IOException("Protected IMS transport unavailable");
                byte[] request = dialogTransport.get().ipsec.wire(message);
                dialogTransport.get().client.send(new DatagramPacket(request, request.length));
            }

            @Override public void reply(String message) throws java.io.IOException {
                if (!ready() || registration.server.isClosed())
                    throw new java.io.IOException("Protected IMS server transport unavailable");
                byte[] response = dialogTransport.get().ipsec.wire(message);
                registration.server.send(new DatagramPacket(response, response.length,
                        peer, dialogTransport.get().peerClientPort));
            }
        }, media, route, localEndpoint, contactEndpoint, pcscf);
        dialog.setSecurityVerify(registration.active.verify);
        byte[] buffer = new byte[65535];
        DatagramPacket packet = new DatagramPacket(buffer, buffer.length);
        int inviteOnServer = 0, inviteOnOtherSelector = 0;
        try (QuarkImsOutgoingCallChannel channel = QuarkImsOutgoingCallChannel.open(dialog)) {
            System.out.println("IMS_CALL_BACKEND_READY=" + (dialog.snapshot().ready() ? 1 : 0));
            QuarkImsOutgoingCallChannel.State last = QuarkImsOutgoingCallChannel.State.IDLE;
            // Only the LTE session yields. Require stable, validated Wi-Fi and wait
            // until the call dialog is idle before releasing the cellular registration.
            android.net.ConnectivityManager connectivity = network == null ? null
                    : context.getSystemService(android.net.ConnectivityManager.class);
            long retryAt = android.os.SystemClock.elapsedRealtime() + iwlanRetryDelay();
            long checkAt = 0, wifiReadySince = -1;
            boolean wifiReady = false;
            while (!bearerLost.get() && registration.ready(android.os.SystemClock.elapsedRealtime())) {
                long time = android.os.SystemClock.elapsedRealtime();
                if (connectivity != null && time >= retryAt && time >= checkAt) {
                    checkAt = time + 1000;
                    wifiReady = QuarkIwlanIke.mayReturnFromLte(connectivity);
                    if (!wifiReady) wifiReadySince = -1;
                    else if (wifiReadySince < 0) wifiReadySince = time;
                }
                synchronized (dialog) {
                    if (wifiReady && time - wifiReadySince >= 5000 && idle(dialog.snapshot().state)) {
                        android.util.Log.i("QuarkImsBoot", "IMS_IWLAN_RETURN_READY=1");
                        return true;
                    }
                    if (idle(dialog.snapshot().state) && dialogTransport.get() != registration.active) {
                        transportForDialog(dialog, dialogTransport, registration.active, local);
                    }
                }
                registration.tick(android.os.SystemClock.elapsedRealtime(), idle(dialog.snapshot().state));
                dialog.tick();
                QuarkImsOutgoingCallChannel.State now = dialog.snapshot().state;
                if (now != last) {
                    System.out.println("IMS_CALL_PHASE=" + now.name());
                    if (last == QuarkImsOutgoingCallChannel.State.ACTIVE) media.reportCapture();
                    last = now;
                }
                for (DatagramSocket socket : registration.sockets()) {
                    if (socket == null || socket.isClosed()) continue;
                    socket.setSoTimeout(100);
                    packet.setLength(buffer.length);
                    try {
                        socket.receive(packet);
                    } catch (SocketTimeoutException ignored) {
                        continue;
                    }
                    boolean serverLeg = socket == registration.server;
                    String message = new String(buffer, 0, packet.getLength(), StandardCharsets.ISO_8859_1);
                    boolean expectedPeer = peer.equals(packet.getAddress());
                    Transport leg = expectedPeer ? registration.leg(socket, packet.getPort()) : null;
                    if (message.startsWith("BYE ")) {
                        android.util.Log.i("QuarkImsMedia", "IMS_REMOTE_BYE_SEEN leg=" + (serverLeg ? 1 : 0)
                                + " peer=" + (expectedPeer ? 1 : 0) + " port=" + (leg == null ? 0 : 1));
                    }
                    if (leg == null || registration.receive(message, leg,
                            android.os.SystemClock.elapsedRealtime())) continue;
                    if (leg == registration.pending) continue;
                    synchronized (dialog) {
                        if (message.startsWith("INVITE ")) {
                            if (serverLeg) {
                                if (++inviteOnServer == 1) System.out.println("IMS_CALL_INVITE_SERVER_LEG=1");
                            } else if (++inviteOnOtherSelector == 1) {
                                System.out.println("IMS_CALL_INVITE_OTHER_SELECTOR=1");
                            }
                            if (idle(dialog.snapshot().state)) {
                                transportForDialog(dialog, dialogTransport, leg, local);
                            }
                        }
                        if (leg == dialogTransport.get()) dialog.receive(message, serverLeg);
                    }
                }
            }
        } finally {
            dialog.onTransportLost();
            System.out.println("IMS_CALL_INVITE_SERVER_TOTAL=" + inviteOnServer);
            System.out.println("IMS_CALL_INVITE_OTHER_SELECTOR_TOTAL=" + inviteOnOtherSelector);
            System.out.println("IMS_CALL_RTP_TX_OBSERVED=" + (media.transmitted() ? 1 : 0));
            System.out.println("IMS_CALL_RTP_RX_PLAYED=" + (media.playedReceived() ? 1 : 0));
        }
        return false;
    }

    private static void transportForDialog(QuarkImsSipDialog dialog,
            java.util.concurrent.atomic.AtomicReference<Transport> target, Transport transport, InetAddress local) {
        dialog.updateRegistrationTransport(transport.endpoint(local), transport.verify);
        target.set(transport);
    }

    private static long iwlanRetryDelay() {
        String delay = System.getenv("QUARK_IMS_IWLAN_RETRY_DELAY");
        return delay != null && delay.matches("[0-9]{1,2}")
                ? 1000L * Integer.parseInt(delay) : 0L;
    }

    private static String[] exchangeOptions(QuarkImsSipOrigination.Route route, String home,
            String local, String pcscf, DatagramSocket[] sockets, int[] expectedPorts,
            InetAddress peer, boolean ownRegistration) throws java.io.IOException {
        String callId = UUID.randomUUID().toString().replace("-", "");
        String branch = UUID.randomUUID().toString().replace("-", "");
        String fromTag = UUID.randomUUID().toString().replace("-", "");
        String targetKind = ownRegistration ? "registered_identity" : "home_domain";
        byte[] request = ascii(QuarkImsSipOrigination.options(route, home, local, pcscf,
                callId, branch, fromTag, ownRegistration));
        sockets[0].send(new DatagramPacket(request, request.length));
        System.out.println("IMS_REGISTRATION_OPTIONS_SENT=1 target=" + targetKind);
        String[] response = receiveResponse(sockets, expectedPorts, peer, callId, "1 OPTIONS", 9);
        if (response == null) {
            System.out.println("IMS_REGISTRATION_OPTIONS_TIMEOUT=1 target=" + targetKind);
        } else {
            System.out.println("IMS_REGISTRATION_OPTIONS_RESPONSE="
                    + Integer.parseInt(response[0].substring(8, 11)) + " target=" + targetKind);
            String warning = optionalHeader(response, "Warning");
            Matcher code = Pattern.compile("^([0-9]{3})(?: |$)").matcher(warning == null ? "" : warning);
            System.out.println("IMS_REGISTRATION_OPTIONS_HEADERS allow="
                    + (optionalHeader(response, "Allow") != null)
                    + " retry_after=" + (optionalHeader(response, "Retry-After") != null)
                    + " warning_code=" + (code.find() ? code.group(1) : "none")
                    + " warning_class=" + warningCategory(warning));
        }
        return response;
    }

    private static String[] receiveRegister(DatagramSocket[] sockets, int[] expectedPorts,
            InetAddress peer, String callId, int sequence, int timeout) throws java.io.IOException {
        return receiveResponse(sockets, expectedPorts, peer, callId, sequence + " REGISTER", timeout);
    }

    private static String[] receiveResponse(DatagramSocket[] sockets, int[] expectedPorts,
            InetAddress peer, String callId, String expectedCseq, int timeout)
            throws java.io.IOException {
        return receiveResponse(sockets, expectedPorts, peer, callId, expectedCseq, timeout, null);
    }

    static String[] receiveLteRenewal(DatagramSocket[] sockets, int[] expectedPorts,
            InetAddress peer, String callId, int sequence, LteRenewal renewal) throws java.io.IOException {
        return receiveResponse(sockets, expectedPorts, peer, callId, sequence + " REGISTER", 12, renewal);
    }

    private static String[] receiveResponse(DatagramSocket[] sockets, int[] expectedPorts,
            InetAddress peer, String callId, String expectedCseq, int timeout, LteRenewal renewal)
            throws java.io.IOException {
        long deadline = android.os.SystemClock.elapsedRealtime() + timeout * 1000L;
        String[] paths = {"register", "other_negotiated"};
        byte[] response = new byte[16384];
        Pattern statusPattern = Pattern.compile("^SIP/2[.]0 ([1-6][0-9]{2})(?: |$)");
        Pattern requestPattern = Pattern.compile("^(OPTIONS|NOTIFY|MESSAGE|INVITE|REGISTER)"
                + " [^\r\n]+ SIP/2[.]0$");
        while (android.os.SystemClock.elapsedRealtime() < deadline) {
            if (renewal != null) {
                if (renewal.bearerLost.get()) return null;
                renewal.sendIfDue(sockets[0]);
            }
            for (int i = 0; i < sockets.length; ++i) {
                long limit = renewal == null ? deadline : Math.min(deadline, renewal.sendAt);
                long remaining = limit - android.os.SystemClock.elapsedRealtime();
                if (remaining <= 0) break;
                DatagramSocket socket = sockets[i];
                socket.setSoTimeout((int) Math.min(240, remaining));
                DatagramPacket packet = new DatagramPacket(response, response.length);
                try { socket.receive(packet); } catch (SocketTimeoutException expired) { continue; }
                if (!peer.equals(packet.getAddress()) || packet.getPort() != expectedPorts[i]) {
                    if (renewal != null) ++renewal.otherEndpoint;
                    continue;
                }
                String[] lines = new String(response, 0, packet.getLength(),
                        StandardCharsets.ISO_8859_1).replaceAll("\\r\\n[ \\t]+", " ").split("\r\n");
                if (lines.length == 0) continue;
                Matcher statusLine = statusPattern.matcher(lines[0]);
                if (statusLine.find()) {
                    int status = Integer.parseInt(statusLine.group(1));
                    boolean matches = callId.equals(optionalHeader(lines, "Call-ID"))
                            && expectedCseq.equalsIgnoreCase(optionalHeader(lines, "CSeq"));
                    if (renewal != null) {
                        matches &= renewal.matchesBranch(optionalHeader(lines, "Via"));
                        if (!matches) ++renewal.otherResponse;
                        else if (status < 200) renewal.onProvisional();
                    }
                    System.out.println("IMS_IPSEC_SIP_RX path=" + paths[i] + " status=" + status
                            + " matches_register=" + matches);
                    if (matches && status >= 200) return lines;
                    continue;
                }
                Matcher incoming = requestPattern.matcher(lines[0]);
                System.out.println("IMS_IPSEC_SIP_RX path=" + paths[i] + " request="
                        + (incoming.matches() ? incoming.group(1) : "unrecognized"));
            }
        }
        return null;
    }

    static final class LteRenewal {
        private final byte[] wire;
        private final Pattern branch;
        private final java.util.concurrent.atomic.AtomicBoolean bearerLost;
        private long sendAt;
        private long interval = 500;
        private int sent;
        private int otherEndpoint;
        private int otherResponse;
        private boolean provisional;

        LteRenewal(byte[] wire, String branch, java.util.concurrent.atomic.AtomicBoolean bearerLost) {
            this.wire = wire;
            this.bearerLost = bearerLost;
            this.branch = Pattern.compile("(?:^|;)\\s*(?i:branch)\\s*=\\s*"
                    + Pattern.quote("z9hG4bK" + branch) + "(?:[;,\\s]|$)");
        }

        boolean matchesBranch(String via) {
            return via != null && branch.matcher(via).find();
        }

        void onProvisional() {
            provisional = true;
            interval = 4000;
        }

        void sendIfDue(DatagramSocket client) throws java.io.IOException {
            long now = android.os.SystemClock.elapsedRealtime();
            if (now < sendAt) return;
            // Retransmit the same transaction and digest through the existing protected socket.
            client.send(new DatagramPacket(wire, wire.length));
            ++sent;
            sendAt = now + interval;
            interval = provisional ? 4000 : Math.min(4000, interval * 2);
        }

        void report(String[] response, int[] before, int[] after) {
            String status = response == null ? "timeout" : response[0].substring(8, 11);
            android.util.Log.i("QuarkImsBoot", "IMS_LTE_REFRESH_TRACE status=" + status
                    + " sends=" + sent + " esp_out=" + delta(before[0], after[0])
                    + " esp_in_client=" + delta(before[1], after[1])
                    + " esp_in_server=" + delta(before[2], after[2])
                    + " other_endpoint=" + otherEndpoint + " other_response=" + otherResponse);
        }

        private static int delta(int before, int after) {
            return before >= 0 && after >= before ? after - before : -1;
        }
    }

    private static int[] renewalCounters(String ue, String proxy, long out, long inClient, long inServer) {
        return new int[]{
            renewalCount(ue, proxy, out),
            renewalCount(proxy, ue, inClient),
            renewalCount(proxy, ue, inServer)
        };
    }

    private static int renewalCount(String source, String destination, long spi) {
        try {
            return Integer.parseInt(packetCount(source, destination, spi));
        } catch (NumberFormatException unavailable) {
            return -1;
        }
    }

    private static final class EspTrace implements AutoCloseable {
        private PacketCounter outbound;
        private PacketCounter inbound;
        private java.util.Map<String, Long> before;
        private boolean ready;

        static EspTrace start(String iface, String local, String peer, long peerServerSpi, long peerClientSpi,
                long localClientSpi, long localServerSpi) throws Exception {
            EspTrace trace = new EspTrace();
            if (!"1".equals(System.getenv("QUARK_IMS_CAPTURE_ESP"))) return trace;
            if (!iface.matches("rmnet[A-Za-z0-9_]{0,12}") || !local.matches("[0-9a-fA-F:.]+")
                    || !peer.matches("[0-9a-fA-F:.]+"))
                throw new IllegalArgumentException("Invalid modem capture interface");
            trace.before = xfrmErrors();
            try {
                trace.outbound = new PacketCounter(iface, "out", local, peer, peerServerSpi, peerClientSpi);
                trace.inbound = new PacketCounter(iface, "in", peer, local, localClientSpi, localServerSpi);
                trace.ready = trace.outbound.awaitReady() && trace.inbound.awaitReady();
                System.out.println("IMS_IPSEC_NETDEV_CAPTURE_READY=" + (trace.ready ? 1 : 0));
                if (!trace.ready) throw new IllegalStateException("ESP capture did not start");
                return trace;
            } catch (Exception error) {
                trace.close();
                throw error;
            }
        }

        private static java.util.Map<String, Long> xfrmErrors() {
            java.util.Map<String, Long> values = new java.util.TreeMap<>();
            try (java.io.BufferedReader input = new java.io.BufferedReader(
                    new java.io.FileReader("/proc/net/xfrm_stat"))) {
                for (String line; (line = input.readLine()) != null; ) {
                    String[] fields = line.trim().split("\\s+");
                    if (fields.length == 2 && fields[0].matches("Xfrm(?:In|Out)[A-Za-z]+")
                            && fields[1].matches("[0-9]+"))
                        values.put(fields[0], Long.parseLong(fields[1]));
                }
            } catch (Exception unavailable) {
                values.clear();
            }
            return values;
        }

        @Override public void close() {
            if (outbound != null) outbound.stop();
            if (inbound != null) inbound.stop();
            if (!ready || outbound == null || inbound == null) return;
            System.out.println("IMS_IPSEC_NETDEV_ESP outbound=" + outbound.packets.get()
                    + " inbound=" + inbound.packets.get()
                    + " outbound_register_sa=" + outbound.primary.get()
                    + " inbound_register_sa=" + inbound.primary.get()
                    + " outbound_other_negotiated_sa=" + outbound.secondary.get()
                    + " inbound_other_negotiated_sa=" + inbound.secondary.get()
                    + " inbound_unmatched_sa=" + (inbound.packets.get()
                            - inbound.primary.get() - inbound.secondary.get())
                    + " outbound_capture_drops="
                    + outbound.dropped + " inbound_capture_drops=" + inbound.dropped);
            java.util.Map<String, Long> after = xfrmErrors();
            StringBuilder changes = new StringBuilder();
            for (java.util.Map.Entry<String, Long> item : after.entrySet()) {
                Long previous = before.get(item.getKey());
                if (previous != null && item.getValue() > previous)
                    changes.append(' ').append(item.getKey()).append('=')
                            .append(item.getValue() - previous);
            }
            System.out.println("IMS_IPSEC_XFRM_ERROR_DELTA="
                    + (before.isEmpty() || after.isEmpty() ? "unavailable"
                    : changes.length() == 0 ? "none" : changes.substring(1)));
        }
    }

    private static final class PacketCounter {
        final Process process;
        final java.util.concurrent.CountDownLatch listening = new java.util.concurrent.CountDownLatch(1);
        final java.util.concurrent.atomic.AtomicInteger packets = new java.util.concurrent.atomic.AtomicInteger();
        final Thread stdout;
        final Thread stderr;
        final long primarySpi;
        final long secondarySpi;
        final java.util.concurrent.atomic.AtomicInteger primary = new java.util.concurrent.atomic.AtomicInteger();
        final java.util.concurrent.atomic.AtomicInteger secondary = new java.util.concurrent.atomic.AtomicInteger();
        volatile boolean active;
        volatile String dropped = "unavailable";

        PacketCounter(String iface, String direction, String source, String destination,
                long primarySpi, long secondarySpi) throws java.io.IOException {
            this.primarySpi = primarySpi;
            this.secondarySpi = secondarySpi;
            String protocol = source.contains(":") ? "ip6 protochain 50" : "ip proto 50";
            String filter = protocol + " and src host " + source + " and dst host " + destination;
            process = new ProcessBuilder("/system/bin/tcpdump", "-t", "-p", "-nn", "-q", "-l",
                    "--immediate-mode", "-s", "80", "-i", iface, "-Q", direction, filter).start();
            stdout = new Thread(new Runnable() {
                @Override public void run() { read(false); }
            });
            stderr = new Thread(new Runnable() {
                @Override public void run() { read(true); }
            });
            stdout.setDaemon(true);
            stderr.setDaemon(true);
            stdout.start();
            stderr.start();
        }

        void read(boolean diagnostics) {
            try (java.io.BufferedReader stream = new java.io.BufferedReader(new java.io.InputStreamReader(
                    diagnostics ? process.getErrorStream() : process.getInputStream(),
                    StandardCharsets.US_ASCII))) {
                Pattern drops = Pattern.compile("^\\s*([0-9]+) packets? dropped by kernel\\s*$");
                Pattern esp = Pattern.compile("ESP[(]spi=0x([0-9a-f]{1,8})(?:,|[)])",
                        Pattern.CASE_INSENSITIVE);
                for (String line; (line = stream.readLine()) != null; ) {
                    if (!diagnostics) {
                        Matcher match = esp.matcher(line);
                        if (match.find()) {
                            packets.incrementAndGet();
                            long spi = Long.parseLong(match.group(1), 16);
                            if (spi == primarySpi) primary.incrementAndGet();
                            else if (spi == secondarySpi) secondary.incrementAndGet();
                        }
                    } else if (line.startsWith("listening on ")) {
                        active = true;
                        listening.countDown();
                    } else {
                        Matcher match = drops.matcher(line);
                        if (match.matches()) dropped = match.group(1);
                    }
                }
            } catch (java.io.IOException ignored) {
                // The process is stopped after collecting the counters.
            } finally {
                if (diagnostics) listening.countDown();
            }
        }

        boolean awaitReady() throws InterruptedException {
            return listening.await(4, TimeUnit.SECONDS) && active && process.isAlive();
        }

        void stop() {
            process.destroy();
            try {
                process.waitFor(1, TimeUnit.SECONDS);
                stdout.join(1000);
                stderr.join(1000);
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
            }
        }
    }

    private static void logPacketCounts(String ue, String proxy, long outboundSpi, long inboundSpi,
            long otherInboundSpi) {
        System.out.println("IMS_IPSEC_ESP_PACKETS outbound=" + packetCount(ue, proxy, outboundSpi)
                + " inbound=" + packetCount(proxy, ue, inboundSpi)
                + " inbound_other_sa=" + packetCount(proxy, ue, otherInboundSpi));
    }

    private static String packetCount(String src, String dst, long spi) {
        if (!src.matches("[0-9A-Fa-f:]+") || !dst.matches("[0-9A-Fa-f:]+")) return "unavailable";
        String command = "ip " + (src.contains(":") ? "-6" : "-4") + " -s xfrm state get src " + src + " dst " + dst + " proto esp spi " + spi
                + " | awk -F '[(), ]+' '{for(i=2;i<=NF;i++)if($i==\"packets\" && $(i-1) ~ /^[0-9]+$/){print $(i-1); exit}}'";
        try {
            Process task = new ProcessBuilder("/system/bin/sh", "-c", command)
                    .redirectError(new java.io.File("/dev/null")).start();
            try {
                if (!task.waitFor(3, TimeUnit.SECONDS)) return "unavailable";
                java.io.BufferedReader result = new java.io.BufferedReader(
                        new java.io.InputStreamReader(task.getInputStream(), StandardCharsets.US_ASCII));
                String count = result.readLine();
                return count != null && count.matches("[0-9]+") ? count : "unavailable";
            } finally {
                task.destroy();
            }
        } catch (Exception unavailable) {
            return "unavailable";
        }
    }

    void install(String ue, String proxy, int ueC, int ueS, int pcC, int pcS,
            long ueCspi, long ueSspi, long pcCspi, long pcSspi, String cipher, String ik, String ck)
            throws Exception {
        state(ue, proxy, pcSspi, cipher, ik, ck);
        state(proxy, ue, ueCspi, cipher, ik, ck);
        state(ue, proxy, pcCspi, cipher, ik, ck);
        state(proxy, ue, ueSspi, cipher, ik, ck);
        policy("out", ue, proxy, ueC, pcS, pcSspi);
        policy("in", proxy, ue, pcS, ueC, ueCspi);
        policy("out", ue, proxy, ueS, pcC, pcCspi);
        policy("in", proxy, ue, pcC, ueS, ueSspi);
    }

    private void state(String src, String dst, long spi, String cipher, String ik, String ck)
            throws Exception {
        String selector = "src " + src + " dst " + dst + " proto esp spi " + spi;
        String encryption = "aes-cbc".equals(cipher) ? "cbc(aes) 0x" + ck : "ecb(cipher_null) \"\"";
        add("state", selector, " mode transport replay-window 32 auth-trunc hmac(sha1) 0x" + ik
                + " 96 enc " + encryption + " limit time-hard " + lifetime);
    }

    private void policy(String dir, String src, String dst, int from, int to, long spi)
            throws Exception {
        String prefix = src.contains(":") ? "/128" : "/32";
        String selector = "src " + src + prefix + " dst " + dst + prefix + " proto 17 sport "
                + from + " dport " + to + " dir " + dir;
        add("policy", selector, (tunnel == null ? "" : " priority 43175") + " limit time-hard " + lifetime + " tmpl src " + src + " dst "
                + dst + " proto esp spi " + spi + " mode transport level required"
                + (tunnel == null ? "" : " " + tunnel.template(dir)));
    }

    private void add(String kind, String selector, String attributes) throws Exception {
        if (!ip("xfrm " + kind + " add " + selector + attributes)) {
            System.out.println("IMS_IPSEC_REJECTED kind=" + kind);
            throw new IllegalStateException("XFRM configuration rejected");
        }
        cleanup.push("xfrm " + kind + " delete " + selector);
    }

    private static boolean ip(String command) throws Exception {
        Process task = new ProcessBuilder("/system/bin/ip", "-batch", "-")
                .redirectError(new java.io.File("/dev/null"))
                .redirectOutput(new java.io.File("/dev/null")).start();
        try {
            try (OutputStream input = task.getOutputStream()) {
                input.write(ascii(command + "\n"));
            }
            return task.waitFor(4, TimeUnit.SECONDS) && task.exitValue() == 0;
        } finally {
            task.destroy();
        }
    }

    @Override public void close() {
        boolean removed = true;
        while (!cleanup.isEmpty()) {
            try { removed &= ip(cleanup.pop()); }
            catch (Exception error) { removed = false; }
        }
        System.out.println("IMS_IPSEC_CLEANUP=" + (removed ? 1 : 0));
    }
}
