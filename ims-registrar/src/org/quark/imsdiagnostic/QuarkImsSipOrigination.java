package org.quark.imsdiagnostic;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Selects the registered identity and route used for an originating IMS dialog. */
public final class QuarkImsSipOrigination {
    private static final String MMTEL = "urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel";
    private static final Pattern NAME_ADDR = Pattern.compile("<((?:sips?|tel):[^<>\\s]+)>",
            Pattern.CASE_INSENSITIVE);
    private static final Pattern SIGNAL_HOST = Pattern.compile("(?:\\[[0-9a-fA-F:]+\\]|[0-9.]+):[0-9]{1,5}");
    private static final Pattern TOKEN = Pattern.compile("[a-zA-Z0-9_-]{8,64}");

    private QuarkImsSipOrigination() {}

    public static final class Route {
        private final String identity;
        private final List<String> serviceRoutes;
        private final boolean serviceRouteHeader;
        private final String verifiedPcscf;

        private Route(String identity, List<String> serviceRoutes, boolean serviceRouteHeader,
                String verifiedPcscf) {
            this.identity = identity;
            this.serviceRoutes = Collections.unmodifiableList(serviceRoutes);
            this.serviceRouteHeader = serviceRouteHeader;
            this.verifiedPcscf = verifiedPcscf;
        }

        public boolean hasPublicIdentity() { return identity != null; }

        public boolean hasServiceRoute() { return !serviceRoutes.isEmpty(); }

        public boolean hasServiceRouteHeader() { return serviceRouteHeader; }

        public Route withVerifiedPcscf(String endpoint) {
            if (!hasPublicIdentity() || serviceRouteHeader || !SIGNAL_HOST.matcher(endpoint).matches())
                throw new IllegalArgumentException("Unusable direct IMS route");
            return new Route(identity, serviceRoutes, false, endpoint);
        }

        public boolean canOriginateVia(String endpoint) {
            return hasPublicIdentity() && (hasServiceRoute() || endpoint.equals(verifiedPcscf));
        }
    }

    public static Route fromRegistration(String[] response, String temporaryIdentity) {
        if (response.length == 0 || !response[0].matches("SIP/2[.]0 200(?: .*)?"))
            throw new IllegalArgumentException("REGISTER has not been accepted");
        String identity = null;
        boolean serviceRouteHeader = false;
        List<String> routes = new ArrayList<>();
        for (String line : response) {
            if (line.isEmpty()) break;
            int colon = line.indexOf(':');
            if (colon < 1) continue;
            String name = line.substring(0, colon);
            if (!name.equalsIgnoreCase("P-Associated-URI") && !name.equalsIgnoreCase("Service-Route")) {
                continue;
            }
            if (name.equalsIgnoreCase("Service-Route")) serviceRouteHeader = true;
            Matcher address = NAME_ADDR.matcher(line.substring(colon + 1));
            while (address.find()) {
                String uri = address.group(1);
                if (name.equalsIgnoreCase("P-Associated-URI")) {
                    if (uri.startsWith("sip:") && identity == null
                            && !uri.equalsIgnoreCase(temporaryIdentity)) identity = uri;
                } else if (uri.startsWith("sip:")
                        && Pattern.compile("(?:^|;)lr(?:[;=?]|$)", Pattern.CASE_INSENSITIVE)
                                .matcher(uri).find()) {
                    routes.add("<" + uri + ">");
                }
            }
        }
        return new Route(identity, routes, serviceRouteHeader, null);
    }

    public static String options(Route registration, String homeDomain, String localEndpoint,
            String pcscfEndpoint, String callId, String branch, String fromTag, boolean ownRegistration) {
        if (!registration.hasPublicIdentity() || !homeDomain.matches("[a-zA-Z0-9.-]{5,253}")
                || !SIGNAL_HOST.matcher(localEndpoint).matches()
                || !SIGNAL_HOST.matcher(pcscfEndpoint).matches() || !TOKEN.matcher(callId).matches()
                || !TOKEN.matcher(branch).matches() || !TOKEN.matcher(fromTag).matches()) {
            throw new IllegalArgumentException("Invalid registered IMS route");
        }
        String target = ownRegistration ? registration.identity : "sip:" + homeDomain;
        StringBuilder wire = new StringBuilder();
        wire.append("OPTIONS ").append(target).append(" SIP/2.0\r\n");
        wire.append("Via: SIP/2.0/UDP ").append(localEndpoint).append(";branch=z9hG4bK")
                .append(branch).append(";rport\r\n");
        wire.append("Route: <sip:").append(pcscfEndpoint).append(";lr>\r\n");
        for (String route : registration.serviceRoutes) {
            wire.append("Route: ").append(route).append("\r\n");
        }
        return wire.append("Max-Forwards: 70\r\nFrom: <").append(registration.identity)
                .append(">;tag=").append(fromTag).append("\r\nTo: <").append(target)
                .append(">\r\nCall-ID: ").append(callId).append("\r\nCSeq: 1 OPTIONS\r\n")
                .append("Accept: application/sdp\r\n")
                .append("Content-Length: 0\r\n\r\n").toString();
    }

    public static String invite(Route registration, String destination, String localEndpoint,
            String pcscfEndpoint, String callId, String branch, String fromTag, String offer) {
        return invite(registration, destination, localEndpoint, localEndpoint, pcscfEndpoint,
                callId, branch, fromTag, offer);
    }

    public static String invite(Route registration, String destination, String localEndpoint,
            String contactEndpoint, String pcscfEndpoint, String callId, String branch, String fromTag, String offer)
    {
        if (!registration.canOriginateVia(pcscfEndpoint)
                || !destination.matches("\\+[1-9][0-9]{7,14}")
                || !SIGNAL_HOST.matcher(contactEndpoint).matches()
                || !SIGNAL_HOST.matcher(localEndpoint).matches() || !SIGNAL_HOST.matcher(pcscfEndpoint).matches()
                || !TOKEN.matcher(callId).matches() || !TOKEN.matcher(branch).matches()
                || !TOKEN.matcher(fromTag).matches() || !offer.startsWith("v=0\r\n")
                || !offer.contains("\r\nm=audio ") || !offer.endsWith("\r\n")
                || offer.indexOf(0) >= 0 || offer.getBytes(StandardCharsets.US_ASCII).length > 2048) {
            throw new IllegalArgumentException("Incomplete outbound IMS call prerequisites");
        }
        String target = "tel:" + destination;
        StringBuilder wire = new StringBuilder();
        wire.append("INVITE ").append(target).append(" SIP/2.0\r\n");
        wire.append("Via: SIP/2.0/UDP ").append(localEndpoint).append(";branch=z9hG4bK")
                .append(branch).append(";rport\r\n");
        wire.append("Route: <sip:").append(pcscfEndpoint).append(";lr>\r\n");
        for (String route : registration.serviceRoutes) {
            wire.append("Route: ").append(route).append("\r\n");
        }
        wire.append("Max-Forwards: 70\r\nFrom: <").append(registration.identity)
                .append(">;tag=").append(fromTag).append("\r\n");
        wire.append("To: <").append(target).append(">\r\nCall-ID: ").append(callId)
                .append("\r\nCSeq: 1 INVITE\r\n");
        wire.append("Contact: <sip:").append(contactEndpoint).append(">;audio")
                .append(";+g.3gpp.icsi-ref=\"").append(MMTEL).append("\"\r\n");
        wire.append("P-Preferred-Identity: <").append(registration.identity).append(">\r\n");
        wire.append("P-Preferred-Service: urn:urn-7:3gpp-service.ims.icsi.mmtel\r\n");
        wire.append("Accept-Contact: *;+g.3gpp.icsi-ref=\"").append(MMTEL)
                .append("\";require;explicit\r\n");
        wire.append("Supported: 100rel\r\n");
        wire.append("Accept: application/sdp\r\nContent-Type: application/sdp\r\nContent-Length: ")
                .append(offer.getBytes(StandardCharsets.US_ASCII).length)
                .append("\r\n\r\n").append(offer);
        return wire.toString();
    }
}
