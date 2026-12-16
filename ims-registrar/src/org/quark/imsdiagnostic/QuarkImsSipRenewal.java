package org.quark.imsdiagnostic;

import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Builds a renewal on the active transport while advertising the next IPsec offer. */
public final class QuarkImsSipRenewal {
    private static final Pattern BRANCH = Pattern.compile(";branch=z9hG4bK[A-Za-z0-9]+");
    private static final Pattern SEQUENCE = Pattern.compile("^CSeq: ([0-9]+) REGISTER$");

    private QuarkImsSipRenewal() {}

    public static int renewalDelaySeconds(int grant) {
        if (grant <= 0) return 0;
        return grant > 1200 ? grant - 600 : Math.max(1, grant / 2);
    }

    public static String nextRegister(String request, String branch, String authorization,
            int sequence, int oldClientSpi, int oldServerSpi, int oldClientPort, int serverPort,
            int clientSpi, int serverSpi, int clientPort) {
        if (!branch.matches("[A-Za-z0-9]{8,64}") || sequence <= 0
                || clientSpi == oldClientSpi || serverSpi == oldServerSpi
                || clientSpi == serverSpi || clientPort == oldClientPort
                || clientPort == serverPort || clientPort < 1 || clientPort > 65535
                || !authorization.startsWith("Authorization: ")
                || authorization.indexOf(13) >= 0 || authorization.indexOf(10) >= 0) {
            throw new IllegalArgumentException("Invalid IMS renewal parameters");
        }
        String oldOffer = selectors(oldClientSpi, oldServerSpi, oldClientPort, serverPort);
        String newOffer = selectors(clientSpi, serverSpi, clientPort, serverPort);
        StringBuilder message = new StringBuilder();
        int updated = 0;
        for (String line : request.split("\r\n")) {
            if (line.startsWith("Via: ")) {
                Matcher match = BRANCH.matcher(line);
                if (!match.find()) throw new IllegalArgumentException("Missing SIP branch");
                line = match.replaceFirst(";branch=z9hG4bK" + branch);
                updated |= 1;
            } else if (line.startsWith("CSeq: ")) {
                Matcher match = SEQUENCE.matcher(line);
                if (!match.matches() || Integer.parseInt(match.group(1)) != sequence - 1)
                    throw new IllegalArgumentException("Unexpected SIP sequence");
                line = "CSeq: " + sequence + " REGISTER";
                updated |= 2;
            } else if (line.startsWith("Authorization: ")) {
                line = authorization;
                updated |= 4;
            } else if (line.startsWith("Security-Client: ")) {
                if (!line.contains(oldOffer)) throw new IllegalArgumentException("Missing IPsec offer");
                line = line.replace(oldOffer, newOffer);
                updated |= 8;
            }
            message.append(line).append("\r\n");
        }
        if (updated != 15) throw new IllegalArgumentException("Incomplete SIP REGISTER");
        return message.append("\r\n").toString();
    }

    private static String selectors(int clientSpi, int serverSpi, int clientPort, int serverPort) {
        return ";spi-c=" + clientSpi + ";spi-s=" + serverSpi
                + ";port-c=" + clientPort + ";port-s=" + serverPort;
    }
}
