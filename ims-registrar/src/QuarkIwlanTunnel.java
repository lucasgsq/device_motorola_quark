import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Deque;
import java.util.List;
import java.util.concurrent.TimeUnit;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Routes only traffic sourced from the address authenticated by the ePDG. */
final class QuarkIwlanTunnel implements AutoCloseable {
    private static final String TABLE = "43178";
    private static final String RULE = "9138";
    private static final Pattern SA = Pattern.compile("\\bspi (0x[0-9a-fA-F]+) reqid ([0-9]+) mode tunnel\\b");
    private final Deque<String[]> cleanup = new ArrayDeque<>();
    private final String device;
    private final String inner;
    private final String outerLocal;
    private final String outerPeer;
    private final String outbound;
    private final String inbound;

    private QuarkIwlanTunnel(InetAddress local, InetAddress peer, InetAddress address, String dev) throws IOException {
        if (!(local instanceof Inet4Address) || !(peer instanceof Inet4Address) ||
                !(address instanceof Inet6Address) || address.isLinkLocalAddress() ||
                address.isMulticastAddress() || address.isLoopbackAddress() || address.isAnyLocalAddress() ||
                dev == null || !dev.matches("[a-zA-Z0-9_-]{1,15}")) {
            throw new IOException("Unsupported IWLAN bearer");
        }
        inner = address.getHostAddress();
        if (inner.contains("%")) throw new IOException("Unexpected scoped IWLAN address");
        device = dev;
        outerLocal = local.getHostAddress();
        outerPeer = peer.getHostAddress();
        outbound = findSa(outerLocal, outerPeer);
        inbound = findSa(outerPeer, outerLocal);
    }

    static QuarkIwlanTunnel open(InetAddress local, InetAddress peer, InetAddress address, String device)
            throws IOException {
        QuarkIwlanTunnel tunnel = new QuarkIwlanTunnel(local, peer, address, device);
        boolean ready = false;
        try {
            tunnel.install();
            ready = true;
            return tunnel;
        } finally {
            if (!ready) tunnel.close();
        }
    }

    private void install() throws IOException {
        String source = inner + "/128";
        if (!query("/system/bin/ip", "-6", "route", "show", "table", TABLE).isEmpty()
                || query("/system/bin/ip", "-6", "rule", "show").matches("(?s).*\\b" + RULE + ":.*")) {
            throw new IOException("IWLAN routing reservation occupied");
        }
        // A missing or expired negotiated SA cannot fall back to ordinary Wi-Fi.
        add("/system/bin/ip", "-6 xfrm policy", "dir out src " + source + " dst ::/0",
                "priority 43176 " + template("out"));
        add("/system/bin/ip", "-6 xfrm policy", "dir in src ::/0 dst " + source,
                "priority 43176 " + template("in"));
        String guard = "OUTPUT -s " + source + " -m policy --dir out --pol none -j DROP";
        run("/system/bin/ip6tables", "-w -I " + guard);
        cleanup.push(args("/system/bin/ip6tables", "-w -D " + guard));
        add("/system/bin/ip", "-6 addr", source + " dev lo", "nodad");
        add("/system/bin/ip", "-6 route", "default dev " + device + " table " + TABLE, "src " + inner);
        add("/system/bin/ip", "-6 rule", "pref " + RULE + " from " + source + " lookup " + TABLE, "");
    }

    String template(String direction) {
        boolean transmit = direction.equals("out");
        Matcher sa = SA.matcher(transmit ? outbound : inbound);
        if (!sa.find()) throw new IllegalStateException("Missing IWLAN SA");
        return "tmpl src " + (transmit ? outerLocal : outerPeer) + " dst "
                + (transmit ? outerPeer : outerLocal) + " proto esp spi " + sa.group(1) +
                " reqid " + sa.group(2) + " mode tunnel level required";
    }

    boolean stillActive() {
        try {
            return outbound.equals(findSa(outerLocal, outerPeer)) &&
                    inbound.equals(findSa(outerPeer, outerLocal));
        } catch (IOException lost) {
            return false;
        }
    }

    private static String findSa(String source, String dest) throws IOException {
        String listing = query("/system/bin/ip", "xfrm", "state", "list", "src", source+"/32",
                "dst", dest+"/32", "proto", "esp");
        Matcher matcher = SA.matcher(listing);
        if (!matcher.find()) throw new IOException("IWLAN SA unavailable");
        String result = matcher.group();
        if (matcher.find()) throw new IOException("Ambiguous IWLAN SA");
        return result;
    }

    private void add(String executable, String command, String selector, String options) throws IOException {
        run(executable, command + " add " + selector + " " + options);
        // An address and the pinned policies are removed only after the source rule is removed.
        cleanup.push(args(executable, command + " delete " + selector));
    }

    private static String[] args(String executable, String request) {
        List<String> arguments = new ArrayList<>();
        arguments.add(executable);
        arguments.addAll(Arrays.asList(request.trim().split(" +")));
        return arguments.toArray(new String[0]);
    }

    private static void run(String executable, String request) throws IOException {
        Process process = new ProcessBuilder(args(executable, request)).redirectError(new java.io.File("/dev/null"))
                .redirectOutput(new java.io.File("/dev/null")).start();
        await(process);
    }

    private static String query(String... arguments) throws IOException {
        boolean routeList = arguments.length > 3 && "route".equals(arguments[2]);
        Process process = new ProcessBuilder(arguments)
                .redirectError(new java.io.File("/dev/null")).start();
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(process.getInputStream()))) {
            // Retain only SPI/reqid for SA queries. In particular, never retain or log keys.
            boolean stateList = "xfrm".equals(arguments[1]);
            StringBuilder response = new StringBuilder();
            for (String line; (line = reader.readLine()) != null;) {
                if (stateList) {
                    Matcher match = SA.matcher(line);
                    if (!match.find()) continue;
                    line = match.group();
                }
                response.append(line).append('\n');
            }
            if (!routeList) await(process); // A route table without entries can be absent.
            return response.toString();
        } finally {
            process.destroy();
        }
    }

    private static void await(Process process) throws IOException {
        try {
            if (!process.waitFor(5, TimeUnit.SECONDS) || process.exitValue() != 0)
                throw new IOException("IWLAN network configuration failed");
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
            throw new IOException("IWLAN network configuration interrupted");
        } finally {
            process.destroy();
        }
    }

    @Override public void close() {
        while (!cleanup.isEmpty()) {
            try {
                await(new ProcessBuilder(cleanup.pop()).redirectError(new java.io.File("/dev/null"))
                        .redirectOutput(new java.io.File("/dev/null")).start());
            } catch (IOException failed) {
                System.out.println("IWLAN_ROUTE_CLEANUP_FAILED=1");
            }
        }
    }
}
