package org.quark.imsdiagnostic;

import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.net.UnknownHostException;
import java.util.regex.Pattern;

final class QuarkImsAmrSdp {
    static final int WB_PAYLOAD = 96;
    static final int NB_PAYLOAD = 97;
    private static final Pattern IPV6 = Pattern.compile("[0-9a-fA-F:]{2,39}");
    private static final Pattern IPV4 = Pattern.compile("(?:[0-9]{1,3}[.]){3}[0-9]{1,3}");
    final InetAddress peer;
    final int port;
    final int payload;
    final boolean wideband;
    final int bitRate;
    private final String fmtp;
    private static final int[] NB_RATES = {4750, 5150, 5900, 6700, 7400, 7950, 10200, 12200};
    private static final int[] WB_RATES = {6600, 8850, 12650, 14250, 15850, 18250, 19850, 23050, 23850};

    private QuarkImsAmrSdp(InetAddress peer, int port, int payload, boolean wideband, Fmtp parameters) {
        this.peer = peer;
        this.port = port;
        this.payload = payload;
        this.wideband = wideband;
        this.bitRate = parameters.bitRate;
        this.fmtp = parameters.answer;
    }

    static String offer(InetAddress local, int port, long id) {
        String host = local.getHostAddress();
        String family = local instanceof Inet6Address ? "IP6" : "IP4";
        if (!validLiteral(family, host) || port < 1 || port > 65535 || id < 0)
            throw new IllegalArgumentException("Invalid local media address");
        return "v=0\r\no=- " + id + " 1 IN " + family + " " + host + "\r\ns=-\r\nc=IN " + family + " " + host
                + "\r\nt=0 0\r\nm=audio " + port + " RTP/AVP 96 97\r\n"
                + "a=rtpmap:96 AMR-WB/16000\r\na=fmtp:96 octet-align=1\r\n"
                + "a=rtpmap:97 AMR/8000\r\na=fmtp:97 octet-align=1\r\n"
                + "a=ptime:20\r\na=maxptime:20\r\na=sendrecv\r\n";
    }

    String answerToOffer(InetAddress local, int localPort, long id) {
        String host = local.getHostAddress();
        String family = local instanceof Inet6Address ? "IP6" : "IP4";
        if (!validLiteral(family, host) || localPort < 1 || localPort > 65535 || id < 0)
            throw new IllegalArgumentException("Invalid local media address");
        return "v=0\r\no=- " + id + " 1 IN " + family + " " + host + "\r\ns=-\r\nc=IN " + family + " " + host
                + "\r\nt=0 0\r\nm=audio " + localPort + " RTP/AVP " + payload + "\r\n"
                + "a=rtpmap:" + payload + (wideband ? " AMR-WB/16000" : " AMR/8000") + "\r\n"
                + "a=fmtp:" + payload + " " + fmtp + "\r\na=ptime:20\r\na=maxptime:20\r\na=sendrecv\r\n";
    }

    static QuarkImsAmrSdp answer(String sdp) throws UnknownHostException {
        return parse(sdp, true);
    }

    static QuarkImsAmrSdp incomingOffer(String sdp) throws UnknownHostException {
        return parse(sdp, false);
    }

    private static QuarkImsAmrSdp parse(String sdp, boolean answeringLocalOffer) throws UnknownHostException {
        if (sdp == null || !sdp.startsWith("v=0\r\n") || sdp.length() > 4096)
            throw new IllegalArgumentException("Invalid media answer");
        String host = null, family = null;
        String[] payloads = null;
        int port = 0;
        boolean sessionEnded = false, audio = false, audioSeen = false;
        String[] codecs = new String[128];
        String[] parameters = new String[128];
        for (String line : sdp.split("\\r\\n")) {
            if (line.startsWith("m=")) {
                sessionEnded = true;
                audio = line.startsWith("m=audio ");
                if (!audio) continue;
                if (audioSeen) throw new IllegalArgumentException("Multiple audio streams");
                audioSeen = true;
                String[] parts = line.split(" +");
                if (parts.length < 4 || !"RTP/AVP".equals(parts[2]) || !parts[1].matches("[0-9]{1,5}"))
                    throw new IllegalArgumentException("Unsupported audio transport");
                port = Integer.parseInt(parts[1]);
                payloads = java.util.Arrays.copyOfRange(parts, 3, parts.length);
            } else if ((!sessionEnded || audio)
                    && (line.startsWith("c=IN IP6 ") || line.startsWith("c=IN IP4 "))) {
                family = line.substring(5, 8);
                host = line.substring(9);
            } else if ((!sessionEnded || audio) && (line.equals("a=inactive")
                    || line.equals("a=recvonly") || line.equals("a=sendonly"))) {
                throw new IllegalArgumentException("Audio is not bidirectional");
            } else if (audio && (line.startsWith("a=rtpmap:") || line.startsWith("a=fmtp:"))) {
                int separator = line.indexOf(' ');
                if (separator < 0) continue;
                int payload = dynamicPayload(line.substring(line.indexOf(':') + 1, separator));
                if (payload < 0) continue;
                String attribute = line.substring(separator + 1);
                if (line.startsWith("a=rtpmap:")) codecs[payload] = attribute;
                else parameters[payload] = attribute;
            }
        }
        if (payloads == null || port < 1 || port > 65535 || host == null || !validLiteral(family, host))
            throw new IllegalArgumentException("Missing audio endpoint");
        InetAddress address = InetAddress.getByName(host);
        if (("IP6".equals(family) && !(address instanceof Inet6Address))
                || ("IP4".equals(family) && !(address instanceof Inet4Address)) || address.isAnyLocalAddress()
                || address.isLoopbackAddress() || address.isMulticastAddress() || address.isLinkLocalAddress())
            throw new IllegalArgumentException("Unusable audio endpoint");
        for (String candidate : payloads) {
            int payload = dynamicPayload(candidate);
            if (payload < 0 || codecs[payload] == null || parameters[payload] == null) continue;
            boolean wb = codecs[payload].matches("(?i)AMR-WB/16000(?:/1)?");
            boolean nb = codecs[payload].matches("(?i)AMR/8000(?:/1)?");
            if (!(wb && (!answeringLocalOffer || payload == WB_PAYLOAD)
                    || nb && (!answeringLocalOffer || payload == NB_PAYLOAD))) continue;
            Fmtp fmtp = negotiateFmtp(parameters[payload], wb);
            if (fmtp != null) return new QuarkImsAmrSdp(address, port, payload, wb, fmtp);
        }
        throw new IllegalArgumentException("No compatible octet-aligned AMR codec");
    }

    private static boolean validLiteral(String family, String address) {
        return "IP6".equals(family) ? address.indexOf(':') >= 0 && IPV6.matcher(address).matches()
                : "IP4".equals(family) && IPV4.matcher(address).matches();
    }

    private static int dynamicPayload(String value) {
        if (!value.matches("[0-9]{2,3}")) return -1;
        int payload = Integer.parseInt(value);
        return payload >= 96 && payload <= 127 ? payload : -1;
    }

    private static final class Fmtp {
        final int bitRate;
        final String answer;

        Fmtp(int bitRate, String answer) {
            this.bitRate = bitRate;
            this.answer = answer;
        }
    }

    private static Fmtp negotiateFmtp(String fmtp, boolean wideband) {
        int[] rates = wideband ? WB_RATES : NB_RATES;
        int preferred = wideband ? 2 : 7;
        int mode = preferred;
        boolean aligned = false;
        java.util.Map<String, String> parsed = new java.util.LinkedHashMap<>();
        for (String param : fmtp.split(";")) {
            String[] pair = param.trim().split("=", 2);
            if (pair.length != 2) return null;
            String name = pair[0].trim().toLowerCase(java.util.Locale.ROOT);
            String value = pair[1].trim();
            if (parsed.put(name, value) != null) return null;
            switch (name) {
                case "octet-align":
                    if (!"1".equals(value)) return null;
                    aligned = true;
                    break;
                case "crc":
                case "robust-sorting":
                    if (!"0".equals(value)) return null;
                    break;
                case "mode-set":
                    if (!value.matches("[0-8](?:,[0-8]){0,8}")) return null;
                    boolean[] allowed = new boolean[rates.length];
                    for (String allowedMode : value.split(",")) {
                        int index = allowedMode.charAt(0) - '0';
                        if (index >= allowed.length || allowed[index]) return null;
                        allowed[index] = true;
                    }
                    mode = -1;
                    for (int i = 0; i < allowed.length; ++i) {
                        if (allowed[i] && (mode < 0 || Math.abs(i - preferred) < Math.abs(mode - preferred))) mode = i;
                    }
                    break;
                case "mode-change-capability":
                case "mode-change-period":
                    if (!value.matches("[12]")) return null;
                    break;
                case "mode-change-neighbor":
                    if (!value.matches("[01]")) return null;
                    break;
                case "max-red":
                    if (!value.matches("[0-9]{1,5}")) return null;
                    break;
                default:
                    return null;
            }
        }
        if (!aligned || mode < 0) return null;
        StringBuilder answer = new StringBuilder("octet-align=1;mode-change-capability=2");
        for (String name : new String[]{"crc", "robust-sorting", "mode-set", "mode-change-period",
                "mode-change-neighbor", "max-red"}) {
            if (parsed.containsKey(name)) answer.append(';').append(name).append('=').append(parsed.get(name));
        }
        return new Fmtp(rates[mode], answer.toString());
    }
}
