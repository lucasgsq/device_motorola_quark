import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.os.Looper;
import android.telephony.TelephonyManager;
import android.util.Base64;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.lang.reflect.Method;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.util.ArrayList;
import javax.net.ssl.SSLException;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.List;
import java.util.UUID;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class QuarkUsimRegister {
    private static final Pattern NONCE = Pattern.compile(
            "(?i)(?:^|[,\\s])nonce\\s*=\\s*\"([^\"]+)\"");
    private static final Pattern ALGORITHM = Pattern.compile(
            "(?i)(?:^|[,\\s])algorithm\\s*=\\s*\"?(AKAv[12]-(?:MD5|SHA-256))(?:\"|[,\\s]|$)");
    private static final Pattern STATUS = Pattern.compile("^SIP/2\\.0 ([1-6][0-9]{2})(?:[ \\r]|$)");
    private static final SecureRandom RANDOM = new SecureRandom();

    public static void main(String[] args) {
        int result = 1;
        try {
            String option = args.length >= 2 ? args[1] : "";
            boolean vivo = args.length == 3 && "--vivo".equals(args[2]);
            boolean useQmi = args.length == 3 && "--complete-qmi-aka".equals(args[2]);
            boolean completeAka = useQmi || args.length == 3 && "--complete-aka".equals(args[2]);
            boolean withInstance = completeAka || args.length == 3 && "--with-instance".equals(args[2]);
            boolean tlsOnly = "--tls-preflight".equals(option);
            boolean listOnly = "--pcscf-list".equals(option);
            int proxyIndex = option.startsWith("--pcscf-index=")
                    ? Integer.parseInt(option.substring("--pcscf-index=".length())) : 1;
            boolean announcedTcp = "--pcscf-tcp-announced".equals(option);
            boolean announced = "--pcscf-announced".equals(option);
            boolean tcp = announcedTcp || option.startsWith("--pcscf-tcp=");
            String prefix = tcp ? "--pcscf-tcp=" : "--pcscf-address=";
            String proxyAddress = option.startsWith(prefix) ? option.substring(prefix.length()) : null;
            boolean alternate = "--pcscf-alternate".equals(option);
            if (proxyAddress != null && (!proxyAddress.contains(":")
                    || !proxyAddress.matches("[0-9A-Fa-f:]+")))
                throw new IllegalArgumentException("Expected a numeric IPv6 P-CSCF");
            if (args.length > (vivo || withInstance ? 3 : 2) || (withInstance && proxyAddress == null && !announced) || (withInstance && tcp) || proxyIndex < 1 || (!option.isEmpty()
                    && !tlsOnly && !listOnly && !alternate && !announcedTcp && !announced && proxyAddress == null
                    && !option.startsWith("--pcscf-index=")))
                throw new IllegalArgumentException("Invalid IMS diagnostic option");
            result = run(Integer.parseInt(args[0]), tlsOnly, listOnly, proxyIndex, proxyAddress, alternate, tcp, announcedTcp, announced, vivo, withInstance, completeAka, useQmi);
        } catch (Throwable error) {
            Throwable cause = error.getCause();
            System.out.println("ERROR " + error.getClass().getSimpleName()
                    + (cause == null ? "" : " cause=" + cause.getClass().getSimpleName()));
            if (cause instanceof android.system.ErrnoException)
                System.out.println("SOCKET_ERRNO=" + ((android.system.ErrnoException) cause).errno);
        }
        System.exit(result);
    }

    private static int run(int subId, boolean tlsOnly, boolean listOnly, int proxyIndex,
            String proxyAddress, boolean alternate, boolean tcp, boolean announcedTcp, boolean announced, boolean vivo,
            boolean withInstance, boolean completeAka, boolean useQmi)
            throws Exception {
        Looper.prepareMainLooper();
        Class<?> activity = Class.forName("android.app.ActivityThread");
        Object thread = activity.getMethod("systemMain").invoke(null);
        Context context = (Context) activity.getMethod("getSystemContext").invoke(thread);
        TelephonyManager phone = context.getSystemService(TelephonyManager.class)
                .createForSubscriptionId(subId);
        boolean production = "1".equals(System.getenv("QUARK_IMS_PRODUCTION"));
        String operator = production ? radioProperty("gsm.sim.operator.numeric") : phone.getSimOperator();
        if (production) {
            if (!imsAllowed(subId, operator)) {
                System.out.println("IMS_SUBSCRIPTION_NOT_ELIGIBLE=1");
                return 21;
            }
        } else if (vivo || withInstance || !"72411".equals(operator)) {
            Class<?> properties = Class.forName("android.os.SystemProperties");
            Method get = properties.getMethod("get", String.class);
            String name = (String) get.invoke(null, "gsm.sim.operator.alpha");
            String home = (String) get.invoke(null, "gsm.sim.operator.numeric");
            if (!"72411".equals(home) || !(vivo ? "VIVO" : "Inter Cel").equalsIgnoreCase(name.trim())) {
                System.out.println("EXPECTED_SIM_NOT_CONFIRMED");
                return 2;
            }
            operator = home;
        }
        String imsi = null, domain = null, deviceImei = null;
        if (!tlsOnly && !listOnly) {
            java.io.BufferedReader identity = new java.io.BufferedReader(new java.io.InputStreamReader(
                    System.in, StandardCharsets.US_ASCII));
            String line = identity.readLine();
            if (withInstance) deviceImei = identity.readLine();
            if (line == null || !line.matches("USIM_INPUT [0-9]{15} [23]")) {
                System.out.println("USIM_IDENTITY_UNAVAILABLE");
                return 2;
            }
            imsi = line.substring(11, 26);
            int mncWidth = line.charAt(27) - '0';
            String mnc = imsi.substring(3, 3 + mncWidth);
            if (mncWidth == 2) mnc = "0" + mnc;
            domain = "ims.mnc" + mnc + ".mcc" + imsi.substring(0, 3) + ".3gppnetwork.org";
            if (!imsi.startsWith(operator) || operator.length() != 3 + mncWidth) {
                System.out.println("USIM_HOME_PLMN_MISMATCH");
                return 2;
            }
            System.out.println("USIM_IDENTITY_DERIVED=1 mnc_digits=" + mncWidth
                    + " home_plmn_matches_sim=" + imsi.startsWith(operator) + " realm=" + domain);
        }
        Method getPcscf = LinkProperties.class.getMethod("getPcscfServers");
        Method authenticate = TelephonyManager.class.getMethod(
                "getIccAuthentication", int.class, int.class, String.class);
        ConnectivityManager manager = context.getSystemService(ConnectivityManager.class);
        CountDownLatch completed = new CountDownLatch(1);
        List<InetAddress> proxies = new ArrayList<>();
        Network[] bearer = new Network[1];
        LinkProperties[] bearerLink = new LinkProperties[1];
        java.util.concurrent.atomic.AtomicBoolean bearerLost = new java.util.concurrent.atomic.AtomicBoolean();
        String[] iface = new String[1];
        ConnectivityManager.NetworkCallback callback = new ConnectivityManager.NetworkCallback() {
            @Override public void onLinkPropertiesChanged(Network network, LinkProperties link) {
                if (completed.getCount() == 0) return;
                try {
                    List<?> addresses = (List<?>) getPcscf.invoke(link);
                    System.out.println("IMS_LINK iface=" + link.getInterfaceName()
                            + " pcscf_count=" + addresses.size());
                    for (Object address : addresses) {
                        if (address instanceof InetAddress && !proxies.contains(address))
                            proxies.add((InetAddress) address);
                    }
                    if (!proxies.isEmpty()) {
                        iface[0] = link.getInterfaceName();
                        bearer[0] = network;
                        bearerLink[0] = link;
                        completed.countDown();
                    }
                } catch (ReflectiveOperationException error) {
                    completed.countDown();
                }
            }
            @Override public void onUnavailable() { completed.countDown(); }
            @Override public void onLost(Network network) {
                if (network.equals(bearer[0])) bearerLost.set(true);
            }
        };
        NetworkRequest request = new NetworkRequest.Builder()
                .addTransportType(NetworkCapabilities.TRANSPORT_CELLULAR)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_IMS)
                .removeCapability(NetworkCapabilities.NET_CAPABILITY_NOT_RESTRICTED)
                .setNetworkSpecifier(Integer.toString(subId))
                .build();
        manager.requestNetwork(request, callback, 28000);
        java.util.concurrent.ScheduledExecutorService eligibility = null;
        try {
            if (production) {
                final String homeOperator = operator;
                eligibility = java.util.concurrent.Executors.newSingleThreadScheduledExecutor();
                eligibility.scheduleWithFixedDelay(() -> {
                    if (!imsAllowed(subId, homeOperator)) bearerLost.set(true);
                }, 5, 5, TimeUnit.SECONDS);
            }
            if (!completed.await(28, TimeUnit.SECONDS) || proxies.isEmpty()) {
                System.out.println("NO_PCSCF_ON_IMS_NETWORK");
                return 3;
            }
            if (vivo) {
                Class<?> properties = Class.forName("android.os.SystemProperties");
                String rat = (String) properties.getMethod("get", String.class)
                        .invoke(null, "gsm.network.type");
                if (!"LTE".equals(rat)) {
                    System.out.println("IMS_WWAN_NOT_LTE rat=" + rat + " sip_payload_sent=0");
                    return 3;
                }
                for (int i = 0; i < proxies.size(); i++)
                    System.out.println("IMS_PCSCF index=" + (i + 1) + " addr=" + sipHost(proxies.get(i)));
            }
            if (listOnly || proxyAddress != null || alternate) {
                for (int i = 0; i < proxies.size(); i++)
                    System.out.println("IMS_PCSCF index=" + (i + 1) + " addr=" + sipHost(proxies.get(i)));
                if (listOnly) return 0;
                int match;
                if (alternate) {
                    match = alternateProxy(proxies);
                } else {
                    match = proxies.indexOf(InetAddress.getByName(proxyAddress));
                }
                if (match < 0) {
                    System.out.println("IMS_PCSCF_" + (alternate ? "NO_ALTERNATE" : "EXACT_NOT_ANNOUNCED")
                            + " sip_payload_sent=0");
                    return 3;
                }
                proxyIndex = match + 1;
            }
            if (tlsOnly) return probeTls(bearer[0], proxies);
            if (announcedTcp) {
                int count = Math.min(proxies.size(), 2);
                System.out.println("IMS_PCSCF_TCP_ANNOUNCED count=" + count);
                for (int i = 0; i < count; i++) {
                    InetAddress address = proxies.get(i);
                    System.out.println("IMS_PCSCF_TCP_BEGIN index=" + (i + 1) + " addr=" + sipHost(address));
                    try {
                        int status = registerTcpOnBearer(bearer[0], address, iface[0], imsi, domain);
                        System.out.println("IMS_PCSCF_TCP_END index=" + (i + 1) + " status="
                                + (status == 0 ? "timeout" : Integer.toString(status)));
                    } catch (IOException e) {
                        System.out.println("IMS_PCSCF_TCP_END index=" + (i + 1)
                                + " error=" + e.getClass().getSimpleName());
                    }
                }
                return 0;
            }
            if (announced) {
                proxyIndex = selectAnnouncedProxy(proxies, bearerLink[0]);
                if (proxyIndex == 0) {
                    System.out.println("IMS_PCSCF_NO_USABLE_ADDRESS=1");
                    return 3;
                }
            }
            if (proxyIndex > proxies.size()) {
                System.out.println("IMS_PCSCF_INDEX_UNAVAILABLE index=" + proxyIndex);
                return 3;
            }
            System.out.println("IMS_PCSCF_SELECTED index=" + proxyIndex);
            InetAddress selected = proxies.get(proxyIndex - 1);
            if (tcp)
                return registerTcpOnBearer(bearer[0], selected, iface[0], imsi, domain) == 0 ? 6 : 0;
            String instance = "";
            if (withInstance) {
                Class<?> properties = Class.forName("android.os.SystemProperties");
                Method get = properties.getMethod("get", String.class);
                if (!"LTE".equals(get.invoke(null, "gsm.network.type"))) {
                    System.out.println("IMS_INSTANCE_NOT_ON_LTE");
                    return 2;
                }
                try {
                    String imei = deviceImei;
                    if (imei == null)
                        imei = (String) TelephonyManager.class.getMethod("getImei").invoke(phone);
                    if (imei == null || imei.matches("0+"))
                        throw new IllegalArgumentException("IMEI unavailable");
                    instance = gsmaInstance(imei);
                } catch (ReflectiveOperationException | IllegalArgumentException unavailable) {
                    System.out.println("IMS_INSTANCE_UNAVAILABLE");
                    return 2;
                }
            }
            if (bearerLost.get()) return 20;
            return register(context, bearer[0], selected, iface[0], bearerLost, phone, authenticate, imsi, domain,
                    alternate || vivo || withInstance, instance, completeAka, useQmi);
        } finally {
            if (eligibility != null) eligibility.shutdownNow();
            try { manager.unregisterNetworkCallback(callback); }
            catch (IllegalArgumentException alreadyReleased) { /* Request timed out. */ }
        }
    }

    static int selectAnnouncedProxy(List<InetAddress> proxies, LinkProperties link) {
        if (link == null) return 0;
        boolean ipv4 = false;
        boolean ipv6 = false;
        for (android.net.LinkAddress local : link.getLinkAddresses()) {
            InetAddress address = local.getAddress();
            if (!usableAddress(address)) continue;
            ipv4 |= address instanceof Inet4Address;
            ipv6 |= address instanceof Inet6Address;
        }
        int firstIpv4 = 0;
        for (int i = 0; i < proxies.size(); i++) {
            InetAddress proxy = proxies.get(i);
            if (!usableAddress(proxy)) continue;
            if (ipv6 && proxy instanceof Inet6Address) return i + 1;
            if (ipv4 && proxy instanceof Inet4Address && firstIpv4 == 0) firstIpv4 = i + 1;
        }
        return firstIpv4;
    }

    private static boolean usableAddress(InetAddress address) {
        return !address.isAnyLocalAddress() && !address.isLoopbackAddress()
                && !address.isLinkLocalAddress() && !address.isMulticastAddress();
    }

    private static String radioProperty(String key) throws ReflectiveOperationException {
        return (String) Class.forName("android.os.SystemProperties").getMethod("get", String.class)
                .invoke(null, key);
    }

    private static boolean imsAllowed(int subId, String homeOperator) {
        if (homeOperator == null || !homeOperator.matches("[0-9]{5,6}")) return false;
        try {
            String[] authorization = radioProperty("sys.quark.ims.voice_grant").split(":", -1);
            if (authorization.length < 2 || authorization.length > 3
                    || !Integer.toString(subId).equals(authorization[0])
                    || (authorization.length == 3 && (Integer.parseInt(authorization[2]) & 1) == 0))
                return false;
            long now = android.os.SystemClock.elapsedRealtime();
            long expiresAt = Long.parseLong(authorization[1]);
            return expiresAt > now && expiresAt - now <= 10_000L
                    && "LTE".equals(radioProperty("gsm.network.type"))
                    && homeOperator.equals(radioProperty("gsm.sim.operator.numeric"));
        } catch (ReflectiveOperationException | NumberFormatException unavailable) {
            return false;
        }
    }

    private static int alternateProxy(List<InetAddress> proxies) throws java.net.UnknownHostException {
        InetAddress previous = InetAddress.getByName("2001:12e0:100:7002:a040:7002:a095:58");
        InetAddress preferred = InetAddress.getByName("2001:12e0:100:7001:a040:7001:a095:18c");
        int match = proxies.indexOf(preferred);
        if (match >= 0) return match;
        for (int index = 0; index < proxies.size(); index++) {
            InetAddress proxy = proxies.get(index);
            if (proxy instanceof Inet6Address && !proxy.equals(previous)) return index;
        }
        return -1;
    }

    private static int probeTls(Network network, List<InetAddress> proxies) {
        final int sipsPort = 5061;
        boolean authenticated = false;
        int count = Math.min(proxies.size(), 2);
        System.out.println("IMS_TLS_PREFLIGHT default_sips_port=" + sipsPort
                + " candidate_count=" + count + " sip_payload_sent=0");
        for (int i = 0; i < count; i++) {
            InetAddress proxy = proxies.get(i);
            boolean connected = false;
            try (Socket transport = network.getSocketFactory().createSocket()) {
                transport.connect(new InetSocketAddress(proxy, sipsPort), 3000);
                connected = true;
                transport.setSoTimeout(3500);
                SSLSocketFactory factory = (SSLSocketFactory) SSLSocketFactory.getDefault();
                try (SSLSocket secured = (SSLSocket) factory.createSocket(
                        transport, proxy.getHostAddress(), sipsPort, false)) {
                    SSLParameters params = secured.getSSLParameters();
                    // Require normal trust and an IP identity for this PCO-discovered address.
                    // This is a transport probe, not proof of a provisioned SIP/TLS profile.
                    params.setEndpointIdentificationAlgorithm("HTTPS");
                    secured.setSSLParameters(params);
                    secured.startHandshake();
                    authenticated = true;
                    System.out.println("IMS_TLS_ENDPOINT index=" + (i + 1)
                            + " tcp=connected tls=trusted protocol=" + secured.getSession().getProtocol());
                }
            } catch (java.io.IOException | SecurityException e) {
                System.out.println("IMS_TLS_ENDPOINT index=" + (i + 1)
                        + " tcp=" + (connected ? "connected" : "unavailable")
                        + " tls=" + (e instanceof SSLException ? "rejected" : "unverified")
                        + " detail=" + e.getClass().getSimpleName());
            }
        }
        return authenticated ? 0 : 9;
    }

    static String sipHost(InetAddress address) {
        String host = address.getHostAddress().split("%", 2)[0];
        return address instanceof Inet6Address ? "[" + host + "]" : host;
    }

    static String buildRegister(String localHost, String proxyHost, String suffix,
            String callId, String remoteUri, String domain, String privateId, String publicId, int spiClient,
            int spiServer, int clientPort, int serverPort, String instance, int expires, boolean offerAes) {
        return buildRegister(localHost, proxyHost, suffix, callId, remoteUri, domain, privateId,
                publicId, spiClient, spiServer, clientPort, serverPort, instance, expires, offerAes, false);
    }

    private static String buildRegister(String localHost, String proxyHost, String suffix,
            String callId, String remoteUri, String domain, String privateId, String publicId, int spiClient,
            int spiServer, int clientPort, int serverPort, String instance, int expires, boolean offerAes,
            boolean tcp) {
        String ipsec = "ipsec-3gpp;prot=esp;mod=trans;alg=hmac-sha-1-96";
        String selectors = ";spi-c=" + spiClient + ";spi-s=" + spiServer
                + ";port-c=" + clientPort + ";port-s=" + serverPort;
        String security = (offerAes ? ipsec + ";ealg=aes-cbc" + selectors + ", " : "")
                + ipsec + ";ealg=null" + selectors;
        return String.join("\r\n",
            "REGISTER " + remoteUri + " SIP/2.0",
            "Via: SIP/2.0/" + (tcp ? "TCP " : "UDP ") + localHost + ";branch=z9hG4bK"
                    + suffix + (tcp ? "" : ";rport"),
            "Route: <sip:" + proxyHost + ":5060;lr>",
            "Max-Forwards: 70",
            "From: <" + publicId + ">;tag=" + suffix,
            "To: <" + publicId + ">",
            "Call-ID: " + callId,
            "CSeq: 1 REGISTER",
            "Contact: <sip:" + suffix + "@" + localHost + ">;audio"
                    + ";+g.3gpp.icsi-ref=\"urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel\"" + instance,
            "Expires: " + expires,
            "Supported: path, sec-agree",
            "Require: sec-agree",
            "Proxy-Require: sec-agree",
            "Security-Client: " + security,
            "Authorization: Digest username=\"" + privateId + "\",realm=\"" + domain
                    + "\",nonce=\"\",uri=\"" + remoteUri + "\",response=\"\",integrity-protected=no",
            "Content-Length: 0", "", "");
    }

    private static int registerTcpOnBearer(Network network, InetAddress address, String iface,
            String imsi, String domain) throws Exception {
        try (Socket socket = network.getSocketFactory().createSocket()) {
            System.out.println("REGISTER_TCP_CONNECT pcscf=" + sipHost(address) + " port=5060");
            socket.connect(new InetSocketAddress(address, 5060), 4500);
            System.out.println("REGISTER_TCP_CONNECTED=1");
            return tcpRegister(socket, address, iface, imsi, domain);
        }
    }

    static int tcpRegister(Socket socket, InetAddress proxy, String iface, String imsi, String domain)
            throws Exception {
        InetAddress local = socket.getLocalAddress();
        if (local.isAnyLocalAddress()) throw new IOException("No local SIP address");
        String localHost = sipHost(local) + ":" + socket.getLocalPort();
        String suffix = UUID.randomUUID().toString().replace("-", "");
        String callId = suffix + "@quark";
        String privateId = imsi + "@" + domain;
        // Reserve two distinct local TCP ports for the advertised security selectors.
        try (ServerSocket clientPort = new ServerSocket(0, 1, local);
             ServerSocket serverPort = new ServerSocket(0, 1, local)) {
            String message = buildRegister(localHost, sipHost(proxy), suffix, callId,
                    "sip:" + domain, domain, privateId, "sip:" + privateId,
                    65536 + RANDOM.nextInt(1000000000), 1073741824 + RANDOM.nextInt(1000000000),
                    clientPort.getLocalPort(), serverPort.getLocalPort(), "", 600000, true, true);
            byte[] data = message.getBytes(StandardCharsets.US_ASCII);
            System.out.println("REGISTER_AUDIT transport=TCP temporary_impu=1 contact_user=generated"
                    + " audio=1 auth_nonce=empty auth_response=empty sec_agree=1"
                    + " ipsec_offer=aes-cbc,null expires=600000 distinct_ports=1");
            System.out.println("REGISTER_CORRELATION utc=" + java.time.Instant.now()
                    + " call_id=" + callId + " cseq=1 pcscf=" + sipHost(proxy));
            socket.getOutputStream().write(data);
            socket.getOutputStream().flush();
            System.out.println("REGISTER_SOCKET_SENT=1 transport=TCP iface=" + iface + " bytes="
                    + data.length + " family=" + (proxy instanceof Inet6Address ? 6 : 4));

            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(14);
            BufferedInputStream in = new BufferedInputStream(socket.getInputStream());
            try {
                while (System.nanoTime() < deadline) {
                    String[] lines = readTcpResponse(in, socket, deadline);
                    Matcher status = STATUS.matcher(lines[0]);
                    if (!status.find() || !hasHeader(lines, "CSeq", "1 REGISTER")
                            || !(hasHeader(lines, "Call-ID", callId) || hasHeader(lines, "i", callId)))
                        continue;
                    int code = Integer.parseInt(status.group(1));
                    if (code < 200) {
                        System.out.println("SIP_PROVISIONAL=" + code);
                        continue;
                    }
                    System.out.println("SIP_RESPONSE=" + code);
                    logAnswer(lines);
                    return code;
                }
            } catch (SocketTimeoutException timeout) {
                // A timeout ends this diagnostic. Do not select a different transport or resend.
            }
            System.out.println("SIP_RESPONSE_TIMEOUT");
            return 0;
        }
    }

    private static int readTcpByte(BufferedInputStream in, Socket socket, long deadline)
            throws IOException {
        long remaining = deadline - System.nanoTime();
        if (remaining <= 0) throw new SocketTimeoutException();
        if (in.available() == 0)
            socket.setSoTimeout((int) Math.max(1L, TimeUnit.NANOSECONDS.toMillis(remaining)));
        int value = in.read();
        if (value < 0) throw new EOFException("SIP socket closed");
        return value;
    }

    private static String[] readTcpResponse(BufferedInputStream in, Socket socket, long deadline)
            throws IOException {
        ByteArrayOutputStream headers = new ByteArrayOutputStream();
        int marker = 0;
        while (headers.size() < 16384) {
            int value = readTcpByte(in, socket, deadline);
            // Ignore empty CRLF keep-alives before the SIP status line.
            if (headers.size() == 0 && (value == '\r' || value == '\n')) continue;
            headers.write(value);
            marker = (marker << 8) | value;
            if (marker == 0x0d0a0d0a) break;
        }
        if (marker != 0x0d0a0d0a) throw new IOException("SIP header exceeds limit");
        String[] lines = headers.toString("ISO-8859-1").replaceAll("\\r\\n[ \\t]+", " ")
                .split("\r\n", -1);
        int length = -1;
        for (String line : lines) {
            int colon = line.indexOf(':');
            if (colon < 1) continue;
            String name = line.substring(0, colon);
            if (!name.equalsIgnoreCase("Content-Length") && !name.equalsIgnoreCase("l")) continue;
            String value = line.substring(colon + 1).trim();
            if (length >= 0 || !value.matches("[0-9]{1,5}"))
                throw new IOException("Invalid SIP Content-Length");
            length = Integer.parseInt(value);
        }
        if (length < 0 || length > 65536) throw new IOException("Missing or excessive SIP body length");
        for (int i = 0; i < length; i++) readTcpByte(in, socket, deadline);
        return lines;
    }

    static String gsmaInstance(String imei) {
        if (!imei.matches("[0-9]{15}")) throw new IllegalArgumentException("IMEI format");
        return ";+sip.instance=\"<urn:gsma:imei:" + imei.substring(0, 8) + "-"
                + imei.substring(8, 14) + "-0>\"";
    }

    static int registerIwlan(Context context, InetAddress local, InetAddress proxy,
            String iface, java.util.concurrent.atomic.AtomicBoolean lost, String imsi, String domain,
            String instance, QuarkIwlanTunnel tunnel) throws Exception {
        return register(context, null, proxy, iface, lost, null, null, imsi, domain,
                false, instance, true, true, local, tunnel);
    }

    private static int register(Context context, Network network, InetAddress proxy, String iface,
            java.util.concurrent.atomic.AtomicBoolean bearerLost,
            TelephonyManager phone, Method authenticate, String imsi, String domain,
            boolean statusOnly, String instance, boolean completeAka, boolean useQmi) throws Exception {
        return register(context, network, proxy, iface, bearerLost, phone, authenticate, imsi, domain,
                statusOnly, instance, completeAka, useQmi, null, null);
    }

    private static int register(Context context, Network network, InetAddress proxy, String iface,
            java.util.concurrent.atomic.AtomicBoolean bearerLost, TelephonyManager phone,
            Method authenticate, String imsi, String domain, boolean statusOnly, String instance,
            boolean completeAka, boolean useQmi, InetAddress inner, QuarkIwlanTunnel tunnel) throws Exception {
        try (DatagramSocket socket = new DatagramSocket(null);
             DatagramSocket clientPort = new DatagramSocket(null);
             DatagramSocket serverPort = new DatagramSocket(null)) {
            System.out.println("SOCKET_BIND_LOCAL");
            InetSocketAddress source = inner == null ? new InetSocketAddress(0) : new InetSocketAddress(inner, 0);
            socket.bind(source);
            clientPort.bind(source);
            serverPort.bind(source);
            if (socket.getLocalPort() == clientPort.getLocalPort()
                    || socket.getLocalPort() == serverPort.getLocalPort()
                    || clientPort.getLocalPort() == serverPort.getLocalPort()) {
                System.out.println("IMS_PORTS_NOT_DISTINCT");
                return 4;
            }
            System.out.println("SOCKET_BIND_IMS_NETWORK");
            if (network != null) {
                network.bindSocket(socket);
                network.bindSocket(clientPort);
                network.bindSocket(serverPort);
            }
            System.out.println("SOCKET_CONNECT_PCSCF");
            socket.connect(new InetSocketAddress(proxy, 5060));
            InetAddress local = socket.getLocalAddress();
            if (local.isAnyLocalAddress() || local.isLoopbackAddress()) {
                System.out.println("IMS_SOCKET_NO_LOCAL_ADDRESS");
                return 4;
            }
            String localHost = sipHost(local) + ":" + socket.getLocalPort();
            String suffix = UUID.randomUUID().toString().replace("-", "");
            if (tunnel != null) suffix = suffix.substring(0, 16);
            String callId = suffix + "@quark";
            String remoteUri = "sip:" + domain;
            String privateId = imsi + "@" + domain;
            String publicId = "sip:" + privateId;
            int spiClient = 65536 + RANDOM.nextInt(1000000000);
            int spiServer = 1073741824 + RANDOM.nextInt(1000000000);
            String message = buildRegister(localHost, sipHost(proxy), suffix, callId,
                    remoteUri, domain, privateId, publicId, spiClient, spiServer,
                    clientPort.getLocalPort(), serverPort.getLocalPort(), instance,
                    tunnel == null ? 600000 : 600, tunnel == null);
            if (tunnel != null) message = message.replace("Max-Forwards: 70\r\n",
                    "Max-Forwards: 70\r\nP-Access-Network-Info: IEEE-802.11\r\n");
            byte[] outbound = message.getBytes(StandardCharsets.US_ASCII);
            System.out.println("REGISTER_AUDIT instance=" + (instance.isEmpty() ? 0 : 1)
                    + " temporary_impu=1 contact_user=generated audio=1"
                    + " auth_nonce=empty auth_response=empty sec_agree=1 ipsec_offer=aes-cbc,null expires=600000 distinct_ports=1");
            System.out.println("REGISTER_CORRELATION utc=" + java.time.Instant.now()
                    + " call_id=" + callId + " cseq=1 pcscf=" + sipHost(proxy));
            socket.send(new DatagramPacket(outbound, outbound.length));
            System.out.println("REGISTER_SOCKET_SENT=1 iface=" + iface + " bytes=" + outbound.length
                    + " family=" + (proxy instanceof Inet6Address ? 6 : 4));
            long deadline = android.os.SystemClock.elapsedRealtime() + 14000;
            int requestSequence = 1;
            byte[] buffer = new byte[16384];
            while (android.os.SystemClock.elapsedRealtime() < deadline) {
                socket.setSoTimeout((int) Math.max(1, deadline - android.os.SystemClock.elapsedRealtime()));
                DatagramPacket response = new DatagramPacket(buffer, buffer.length);
                try { socket.receive(response); }
                catch (SocketTimeoutException timeout) { break; }
                String payload = new String(buffer, 0, response.getLength(), StandardCharsets.ISO_8859_1);
                String[] lines = payload.replaceAll("\\r\\n[ \\t]+", " ").split("\r\n");
                Matcher status = STATUS.matcher(lines[0]);
                if (!status.find() || !hasHeader(lines, "Call-ID", callId)
                        || !hasHeader(lines, "CSeq", requestSequence + " REGISTER")) continue;
                int code = Integer.parseInt(status.group(1));
                System.out.println("SIP_RESPONSE=" + code);
                if (code < 200) continue;
                logAnswer(lines);
                if (completeAka) {
                    if (code != 401) return 5;
                    byte[] input = akaInput(lines);
                    if (input == null) {
                        System.out.println("IMS_AKA_CHALLENGE=absent_or_invalid");
                        return 7;
                    }
                    System.out.println("IMS_AKA_CHALLENGE=1");
                    byte[] decoded;
                    try {
                        if (useQmi) {
                            decoded = qmiAka(input);
                        } else {
                            String answer = (String) authenticate.invoke(phone, 2, 129,
                                    Base64.encodeToString(input, Base64.NO_WRAP));
                            decoded = answer == null || answer.isEmpty() ? null
                                    : Base64.decode(answer, Base64.DEFAULT);
                        }
                    } finally {
                        java.util.Arrays.fill(input, (byte) 0);
                    }
                    if (decoded == null) {
                        System.out.println("USIM_AKA_RESPONSE=absent");
                        return 8;
                    }
                    try {
                        int tag = decoded.length == 0 ? 0 : decoded[0] & 255;
                        if (tag == 0xdc && requestSequence == 1 && !bearerLost.get()) {
                            String retryBranch = UUID.randomUUID().toString().replace("-", "");
                            String authorization =
                                    QuarkLiveImsIpsec.resynchronizationAuthorization(
                                            privateId, domain, remoteUri, lines, decoded, retryBranch);
                            String retry = message.replace("branch=z9hG4bK" + suffix,
                                            "branch=z9hG4bK" + retryBranch)
                                    .replace("\r\nCSeq: 1 REGISTER\r\n", "\r\nCSeq: 2 REGISTER\r\n")
                                    .replaceFirst("(?m)^Authorization:[^\r\n]*",
                                            Matcher.quoteReplacement(authorization));
                            byte[] request = retry.getBytes(StandardCharsets.US_ASCII);
                            try {
                                socket.send(new DatagramPacket(request, request.length));
                            } finally {
                                java.util.Arrays.fill(request, (byte) 0);
                            }
                            System.out.println("IMS_AKA_RESYNC_SENT=1");
                            requestSequence = 2;
                            deadline = android.os.SystemClock.elapsedRealtime() + 14000;
                            continue;
                        }
                        if (tag != 0xdb || !validAkaResult(decoded)) {
                            System.out.println("USIM_AKA_RESPONSE="
                                    + (tag == 0xdc ? "synchronization_failure" : "invalid"));
                            return 8;
                        }
                        System.out.println("USIM_AKA_RESPONSE=success");
                        return QuarkLiveImsIpsec.register(context, network, clientPort, serverPort, local, proxy, iface, bearerLost,
                                message, callId, lines, privateId, domain, remoteUri, spiClient,
                                spiServer, decoded, requestSequence, tunnel);
                    } finally {
                        java.util.Arrays.fill(decoded, (byte) 0);
                    }
                }
                if (statusOnly) return 0;
                if (code == 401 || code == 407)
                    return respondToChallenge(lines, phone, authenticate);
                return 5;
            }
            System.out.println("SIP_RESPONSE_TIMEOUT");
            return 6;
        }
    }

    private static void logAnswer(String[] lines) {
        System.out.println("SIP_REASON_PHRASE=" + safeExplanation(lines[0].substring(11)));
        boolean reason = false, warning = false, challenge = false, security = false;
        for (String line : lines) {
            if (line.isEmpty()) break;
            int colon = line.indexOf(':');
            if (colon < 1) continue;
            String name = line.substring(0, colon);
            String value = line.substring(colon + 1).trim();
            if (name.equalsIgnoreCase("Reason")) {
                reason = true;
                Matcher cause = Pattern.compile("(?i)(SIP|Q\\.850)\\s*;\\s*cause\\s*=\\s*(\\d{1,3})").matcher(value);
                if (cause.find()) System.out.println("SIP_REASON_CAUSE=" + cause.group(1) + "/" + cause.group(2));
                Matcher text = Pattern.compile("(?i)\\btext\\s*=\\s*\"([^\"]+)\"").matcher(value);
                if (text.find()) System.out.println("SIP_REASON_TEXT=" + safeExplanation(text.group(1)));
            } else if (name.equalsIgnoreCase("Warning")) {
                warning = true;
                Matcher parts = Pattern.compile("^(\\d{3})\\s+([A-Za-z0-9_.:\\[\\]%-]+)\\s+\"([^\"]+)\"").matcher(value);
                if (parts.find()) {
                    System.out.println("SIP_WARNING=" + parts.group(1) + " "
                            + safeExplanation(parts.group(3)));
                    System.out.println("SIP_WARNING_AGENT=" + parts.group(2));
                }
            } else if (name.equalsIgnoreCase("WWW-Authenticate") || name.equalsIgnoreCase("Proxy-Authenticate")) {
                challenge = true;
            } else if (name.equalsIgnoreCase("Security-Server")) {
                security = true;
            }
        }
        System.out.println("SIP_HEADERS reason=" + reason + " warning=" + warning
                + " challenge=" + challenge + " security_server=" + security);
    }

    private static String safeExplanation(String text) {
        String sanitized = text.trim()
                .replaceAll("(?i)(?:sips?:|tel:|imsi[=: ]+|imei[=: ]+)\\S+", "[redacted]")
                .replaceAll("\\S*[@:./]\\S*", "[redacted]")
                .replaceAll("\\d{4,}", "[redacted]")
                .replaceAll("[^A-Za-z0-9 _-]", " ");
        return sanitized.substring(0, Math.min(sanitized.length(), 140));
    }

    private static boolean hasHeader(String[] lines, String name, String value) {
        for (String line : lines) {
            int colon = line.indexOf(':');
            if (colon > 0 && line.substring(0, colon).equalsIgnoreCase(name)
                    && line.substring(colon + 1).trim().equalsIgnoreCase(value)) return true;
        }
        return false;
    }

    static byte[] akaInput(String[] lines) {
        for (String line : lines) {
            int colon = line.indexOf(':');
            if (colon < 1) continue;
            String header = line.substring(0, colon);
            if (!header.equalsIgnoreCase("WWW-Authenticate")
                    && !header.equalsIgnoreCase("Proxy-Authenticate")) continue;
            String value = line.substring(colon + 1);
            Matcher nonce = NONCE.matcher(value);
            if (!ALGORITHM.matcher(value).find() || !nonce.find()) continue;
            byte[] challenge;
            try { challenge = java.util.Base64.getDecoder().decode(nonce.group(1)); }
            catch (IllegalArgumentException invalid) { continue; }
            if (challenge.length < 32) continue;
            byte[] input = new byte[34];
            input[0] = input[17] = 16;
            System.arraycopy(challenge, 0, input, 1, 16);
            System.arraycopy(challenge, 16, input, 18, 16);
            return input;
        }
        return null;
    }

    private static int respondToChallenge(String[] lines, TelephonyManager phone,
            Method authenticate) throws Exception {
        byte[] input = akaInput(lines);
        if (input == null) {
            System.out.println("IMS_AKA_CHALLENGE=absent_or_invalid");
            return 7;
        }
        System.out.println("IMS_AKA_CHALLENGE=1");
        String answer = (String) authenticate.invoke(phone, 2, 129,
                Base64.encodeToString(input, Base64.NO_WRAP));
        if (answer == null || answer.isEmpty()) {
            System.out.println("USIM_AKA_RESPONSE=absent");
            return 8;
        }
        byte[] decoded = Base64.decode(answer, Base64.DEFAULT);
        int tag = decoded.length == 0 ? 0 : decoded[0] & 255;
        boolean success = tag == 0xdb && validAkaResult(decoded);
        System.out.println("USIM_AKA_RESPONSE=" + (success ? "success"
                : tag == 0xdc ? "synchronization_failure" : "other"));
        return success ? 0 : 8;
    }

    static byte[] authorizeRekey(String[] challenge) throws Exception {
        byte[] input = akaInput(challenge);
        if (input == null) return null;
        try {
            byte[] result = qmiAka(input);
            if (result != null && result.length > 0 && (result[0] & 255) == 0xdb
                    && validAkaResult(result)) return result;
            if (result != null) java.util.Arrays.fill(result, (byte) 0);
            return null;
        } finally {
            java.util.Arrays.fill(input, (byte) 0);
        }
    }

    private static byte[] qmiAka(byte[] input) throws Exception {
        String path = System.getenv("QUARK_IMS_QMI_HELPER");
        if (!"/vendor/bin/quark_ims_uim_aka".equals(path))
            throw new IllegalArgumentException("Missing QMI helper");
        ProcessBuilder builder = new ProcessBuilder(path, "--live-aka")
                .redirectError(ProcessBuilder.Redirect.INHERIT);
        builder.environment().put("LD_LIBRARY_PATH", "/vendor/lib:/system/lib");
        Process process = builder.start();
        byte[] raw = new byte[65];
        java.io.InputStream response = process.getInputStream();
        java.util.concurrent.FutureTask<Integer> readResponse =
                new java.util.concurrent.FutureTask<>(() -> {
                    int size = 0;
                    while (size < raw.length) {
                        int received = response.read(raw, size, raw.length - size);
                        if (received <= 0) break;
                        size += received;
                    }
                    return size;
                });
        Thread reader = new Thread(readResponse, "quark-uim-aka-reader");
        reader.setDaemon(true);
        reader.start();
        try {
            try (java.io.OutputStream request = process.getOutputStream()) {
                request.write(input);
            }
            if (!process.waitFor(16, TimeUnit.SECONDS)) {
                System.out.println("QMI_UIM_TIMEOUT=1");
                return null;
            }
            System.out.println("QMI_UIM_EXIT=" + process.exitValue());
            if (process.exitValue() != 0) return null;
            int size = readResponse.get(2, TimeUnit.SECONDS);
            System.out.println("QMI_AKA_READ_COUNT=" + size);
            return size == 0 || size >= raw.length ? null : java.util.Arrays.copyOf(raw, size);
        } finally {
            process.destroyForcibly();
            try {
                response.close();
            } finally {
                readResponse.cancel(true);
                java.util.Arrays.fill(raw, (byte) 0);
            }
        }
    }

    private static boolean validAkaResult(byte[] data) {
        if (data.length < 4) return false;
        int resSize = data[1] & 255;
        int ckLength = 2 + resSize;
        int ikLength = ckLength + 17;
        return resSize >= 4 && resSize <= 16 && data.length >= ikLength + 17
                && (data[ckLength] & 255) == 16 && (data[ikLength] & 255) == 16;
    }
}
