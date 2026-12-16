import android.content.Context;
import android.content.ContextWrapper;
import android.content.BroadcastReceiver;
import android.content.Intent;
import android.content.IntentFilter;
import android.app.Instrumentation;
import android.os.Handler;
import android.net.ConnectivityManager;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.os.Looper;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.lang.reflect.*;
import java.net.*;
import java.security.cert.X509Certificate;
import java.util.List;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.regex.*;
import static java.nio.charset.StandardCharsets.US_ASCII;

public final class QuarkIwlanIke {
    private static final String IKE = "android.net.ipsec.ike.";
    private static final Class<?>[] NO_TYPES = {};
    private static Class<?> ike(String name) throws ClassNotFoundException { return Class.forName(IKE + name); }
    private static Object make(Class<?> owner, Class<?>[] types, Object... args) throws Exception {
        return owner.getConstructor(types).newInstance(args);
    }
    private static Object invoke(Object object, String name, Class<?>[] types, Object... args)
            throws Exception {
        return object.getClass().getMethod(name, types).invoke(object, args);
    }
    private static Object get(Object object, String name) throws Exception {
        return invoke(object, name, NO_TYPES);
    }
    private static int field(String type, String name) throws Exception {
        return ike(type).getField(name).getInt(null);
    }
    private static void number(Object owner, String key, int value) throws Exception {
        invoke(owner, key, new Class<?>[]{int.class}, value);
    }
    private static void failure(String stage, Throwable error) {
        while (error instanceof InvocationTargetException && error.getCause() != null)
            error = error.getCause();
        System.out.println(stage + "_ERROR=" + error.getClass().getSimpleName());
        String detail = String.valueOf(error.getMessage()).toLowerCase(java.util.Locale.ROOT);
        if (detail.contains("does not belong") || detail.contains("does not match")
                || detail.contains("uid mismatch")) System.out.println(stage + "_PACKAGE_UID_MISMATCH=1");
        if (detail.contains("register") && detail.contains("broadcast"))
            System.out.println(stage + "_BROADCAST_DENIED=1");
        if (detail.contains("permission")) System.out.println(stage + "_PERMISSION_DENIED=1");
        for (StackTraceElement frame : error.getStackTrace()) {
            if (frame.getClassName().startsWith("android.")
                    || frame.getClassName().startsWith("com.android.")) {
                String line = frame.getClassName() + "." + frame.getMethodName();
                if (line.matches("[A-Za-z0-9_.$]+")) System.out.println(stage + "_FRAME=" + line);
            }
        }
        if (error.getCause() != null)
            System.out.println(stage + "_CAUSE=" + error.getCause().getClass().getSimpleName());
        try {
            Object code = get(error, "getErrorType");
            if (code instanceof Integer) System.out.println(stage + "_NOTIFY=" + code);
        } catch (Exception missing) { }
    }
    private static void families(String prefix, List<?> addresses) {
        int v4 = 0, v6 = 0;
        for (Object value : addresses) {
            if (value instanceof LinkAddress) value = ((LinkAddress) value).getAddress();
            if (value instanceof Inet4Address) v4++;
            if (value instanceof Inet6Address) v6++;
        }
        System.out.println(prefix + "_IPV4=" + v4);
        System.out.println(prefix + "_IPV6=" + v6);
    }
    private static Object proposal(String type, boolean forIke) throws Exception {
        Object builder = make(ike(type + "$Builder"), NO_TYPES);
        int aesCbc = field("SaProposal", "ENCRYPTION_ALGORITHM_AES_CBC");
        for (int bits : new int[]{128, 256})
            invoke(builder, "addEncryptionAlgorithm", new Class<?>[]{int.class, int.class}, aesCbc, bits);
        number(builder, "addIntegrityAlgorithm", field("SaProposal", "INTEGRITY_ALGORITHM_HMAC_SHA2_256_128"));
        number(builder, "addIntegrityAlgorithm", field("SaProposal", "INTEGRITY_ALGORITHM_HMAC_SHA1_96"));
        if (forIke) {
            number(builder, "addDhGroup", field("SaProposal", "DH_GROUP_2048_BIT_MODP"));
            for (String group : new String[]{"DH_GROUP_3072_BIT_MODP", "DH_GROUP_4096_BIT_MODP"})
                number(builder, "addDhGroup", field("SaProposal", group));
            for (String algorithm : new String[]{"INTEGRITY_ALGORITHM_HMAC_SHA2_384_192",
                    "INTEGRITY_ALGORITHM_HMAC_SHA2_512_256"})
                number(builder, "addIntegrityAlgorithm", field("SaProposal", algorithm));
            for (String prf : new String[]{"PSEUDORANDOM_FUNCTION_SHA2_384",
                    "PSEUDORANDOM_FUNCTION_SHA2_512"})
                number(builder, "addPseudorandomFunction", field("SaProposal", prf));
            number(builder, "addPseudorandomFunction", field("SaProposal", "PSEUDORANDOM_FUNCTION_SHA2_256"));
            number(builder, "addPseudorandomFunction", field("SaProposal", "PSEUDORANDOM_FUNCTION_HMAC_SHA1"));
        }
        return get(builder, "build");
    }
    private static Object newCallback(Class<?> type, InvocationHandler handler) {
        return java.lang.reflect.Proxy.newProxyInstance(type.getClassLoader(), new Class<?>[]{type}, handler);
    }
    private static final class StandaloneContext extends ContextWrapper {
        private final java.util.Map<BroadcastReceiver,Object[]> registered = new java.util.HashMap<>();
        private final android.content.pm.PackageManager packages;

        StandaloneContext(Context context) throws ReflectiveOperationException {
            super(context);
            android.content.pm.PackageManager manager = context.getPackageManager();
            if (manager == null) {
                // A standalone app_process may have a Binder handle without ActivityThread's PackageManager.
                Class<?> services = Class.forName("android.os.ServiceManager");
                Object binder = services.getMethod("checkService", String.class).invoke(null, "package");
                if (binder == null) throw new IllegalStateException("PackageManager is unavailable");
                Class<?> interfaceType = Class.forName("android.content.pm.IPackageManager");
                Object service = Class.forName("android.content.pm.IPackageManager$Stub")
                        .getMethod("asInterface", android.os.IBinder.class).invoke(null, binder);
                if (service == null) throw new IllegalStateException("PackageManager Binder is unavailable");
                Constructor<?> factory = Class.forName("android.app.ApplicationPackageManager")
                        .getDeclaredConstructor(Class.forName("android.app.ContextImpl"), interfaceType);
                factory.setAccessible(true);
                manager = (android.content.pm.PackageManager) factory.newInstance(context, service);
            }
            packages = manager;
        }

        @Override public android.content.pm.PackageManager getPackageManager() { return packages; }
        @Override public Context getApplicationContext() { return this; }

        @Override public synchronized Intent registerReceiver(BroadcastReceiver receiver,
                IntentFilter filter, String permission, Handler scheduler) {
            try {
                Class<?> dispatcherType = Class.forName("android.app.LoadedApk$ReceiverDispatcher");
                Constructor<?> ctor = dispatcherType.getDeclaredConstructor(BroadcastReceiver.class,
                    Context.class, Handler.class, Instrumentation.class, boolean.class);
                ctor.setAccessible(true);
                Object dispatcher = ctor.newInstance(receiver, this, scheduler, null, true);
                Method binderMethod = dispatcherType.getDeclaredMethod("getIIntentReceiver");
                binderMethod.setAccessible(true);
                Object receiverBinder = binderMethod.invoke(dispatcher);
                Class<?> am = Class.forName("android.app.IActivityManager");
                Class<?> receiverClass = Class.forName("android.content.IIntentReceiver");
                Object service = Class.forName("android.app.ActivityManager").getMethod("getService").invoke(null);
                Method register = am.getMethod("registerReceiverWithFeature",
                        Class.forName("android.app.IApplicationThread"),String.class,String.class,
                        receiverClass,IntentFilter.class,String.class,int.class,int.class);
                Intent result = (Intent) register.invoke(service,null,null,null,receiverBinder,filter,permission,0,0);
                registered.put(receiver,new Object[]{dispatcher,receiverBinder});
                return result;
            } catch (Exception error) {
                throw new IllegalStateException("Unable to register standalone receiver", error);
            }
        }

        @Override public synchronized void unregisterReceiver(BroadcastReceiver receiver) {
            Object[] association = registered.remove(receiver);
            if (association == null) return;
            try {
                Class<?> am = Class.forName("android.app.IActivityManager");
                Class<?> receiverClass = Class.forName("android.content.IIntentReceiver");
                Object service = Class.forName("android.app.ActivityManager").getMethod("getService").invoke(null);
                am.getMethod("unregisterReceiver", receiverClass).invoke(service, association[1]);
            } catch (Exception error) {
                throw new IllegalStateException("Unable to unregister standalone receiver", error);
            }
        }
    }
    private static void logIkeFailure(Throwable error) {
        while (error.getCause() != null && (error instanceof InvocationTargetException
                || error.getClass().getSimpleName().equals("IkeInternalException"))) error = error.getCause();
        android.util.Log.i("QuarkImsBoot", "IMS_IWLAN_START_FAILED=" + error.getClass().getSimpleName());
        for (StackTraceElement frame : error.getStackTrace()) {
            if (!frame.getClassName().startsWith("android.") && !frame.getClassName().startsWith("com.android.")
                    && !frame.getClassName().startsWith("QuarkIwlan")) continue;
            android.util.Log.i("QuarkImsBoot", "IMS_IWLAN_FRAME=" + frame.getClassName()
                    + ":" + frame.getMethodName() + ":" + frame.getLineNumber());
        }
    }

    public static void main(String[] args) {
        int result = 1;
        try { result = run(args); }
        catch (Throwable error) {
            while (error instanceof java.lang.reflect.InvocationTargetException && error.getCause() != null)
                error = error.getCause();
            android.util.Log.i("QuarkImsBoot", "IMS_IWLAN_START_FAILED=" + error.getClass().getSimpleName());
            for (StackTraceElement frame : error.getStackTrace()) {
                android.util.Log.i("QuarkImsBoot", "IMS_IWLAN_FRAME=" + frame.getClassName()
                        + ":" + frame.getMethodName() + ":" + frame.getLineNumber());
            }
            String detail = error.getMessage();
            if (detail != null) {
                for (String token : new String[]{"connectivity", "netd", "ipsec", "permission", "graphics",
                        "package", "socket", "runtime", "denied", "Domain", "not allowed"}) {
                    if (detail.toLowerCase(java.util.Locale.ROOT).contains(token.toLowerCase(java.util.Locale.ROOT)))
                        android.util.Log.i("QuarkImsBoot", "IMS_IWLAN_ERROR_HINT=" + token.replace(' ', '_'));
                }
            }
        }
        System.exit(result);
    }
    static boolean mayReturnFromLte(android.net.ConnectivityManager connectivity) {
        if (!"1".equals(System.getenv("QUARK_IMS_PRODUCTION")) || connectivity == null) return false;
        String sub = System.getenv("QUARK_IMS_SUBSCRIPTION");
        if (sub == null || !sub.matches("[0-9]{1,9}") || !hasVoiceGrant(Integer.parseInt(sub))) return false;
        try {
            for (android.net.Network candidate : connectivity.getAllNetworks()) {
                if (usableWifi(connectivity, candidate)) return true;
            }
        } catch (RuntimeException networkChanging) {
            return false;
        }
        return false;
    }

    private static boolean usableWifi(android.net.ConnectivityManager connectivity, android.net.Network candidate) {
        android.net.NetworkCapabilities caps = connectivity.getNetworkCapabilities(candidate);
        android.net.LinkProperties link = connectivity.getLinkProperties(candidate);
        if (caps == null || link == null || !caps.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI)
                || !caps.hasCapability(android.net.NetworkCapabilities.NET_CAPABILITY_VALIDATED)
                || !caps.hasCapability(android.net.NetworkCapabilities.NET_CAPABILITY_NOT_VPN)) return false;
        for (android.net.LinkAddress address : link.getLinkAddresses()) {
            java.net.InetAddress ip = address.getAddress();
            if (ip instanceof java.net.Inet4Address && !ip.isLinkLocalAddress() && !ip.isLoopbackAddress())
                return true;
        }
        return false;
    }

    private static boolean hasVoiceGrant(int subId) {
        if (!"1".equals(System.getenv("QUARK_IMS_PRODUCTION"))) return true;
        try {
            Class<?> property = Class.forName("android.os.SystemProperties");
            String grant = (String) property.getMethod("get", String.class)
                    .invoke(null, "sys.quark.ims.voice_grant");
            String[] parts = grant.split(":", -1);
            long delta = parts.length == 3 ? Long.parseLong(parts[1]) - android.os.SystemClock.elapsedRealtime() : 0;
            return parts.length == 3 && Integer.toString(subId).equals(parts[0]) && (Integer.parseInt(parts[2]) & 2) != 0 && delta > 0 && delta <= 10_000L;
        } catch (Exception invalidGrant) {
            return false;
        }
    }

    private static int run(String[] args) throws Exception {
        if (args.length != 1 || !args[0].matches("[0-9]+"))
            throw new IllegalArgumentException();
        int subId = Integer.parseInt(args[0]);
        if (!hasVoiceGrant(subId)) return 2;
        BufferedReader input = new BufferedReader(new InputStreamReader(System.in, US_ASCII));
        Matcher identity = Pattern.compile("USIM_INPUT ([0-9]{15}) ([23])").matcher(input.readLine() + "");
        String deviceId = input.readLine();
        Class<?> properties = Class.forName("android.os.SystemProperties");
        String plmn = (String) properties.getMethod("get", String.class).invoke(null, "gsm.sim.operator.numeric");
        if (plmn == null || !plmn.matches("[0-9]{5,6}") ||
                deviceId == null || !deviceId.matches("[0-9]{15}")) return 2;
        if (!identity.matches() || !identity.group(1).startsWith(plmn)
                || plmn.length() != 3 + Integer.parseInt(identity.group(2))) {
            System.out.println("USIM_VALID=0");
            return 2;
        }
        String realm = "mnc" + (plmn.length() == 5 ? "0" : "") + plmn.substring(3)
                + ".mcc" + plmn.substring(0, 3);
        String nai = "0" + identity.group(1) + "@nai.epc." + realm + ".3gppnetwork.org";
        String epdg = "epdg.epc." + realm + ".pub.3gppnetwork.org";
        System.out.println("USIM_VALID=1");
        // app_process has no bindApplication transaction to provide its Binder service cache.
        Class<?> manager = Class.forName("android.os.ServiceManager");
        Method checkService = manager.getMethod("checkService", String.class);
        java.util.Map<String, android.os.IBinder> services = new java.util.HashMap<>();
        for (String name : new String[]{"package", "power", "alarm", "ipsec", "connectivity",
                "phone", "isub", "appops", "activity", "netd", "telephony.registry", "permissionmgr"}) {
            android.os.IBinder binder = (android.os.IBinder) checkService.invoke(null, name);
            if (binder != null) services.put(name, binder);
        }
        if (!services.isEmpty())
            manager.getMethod("initServiceCache", java.util.Map.class).invoke(null, services);
        Looper.prepareMainLooper();
        Class<?> activityThread = Class.forName("android.app.ActivityThread");
        Object thread = activityThread.getMethod("systemMain").invoke(null);
        Context context = (Context) activityThread.getMethod("getSystemContext").invoke(thread);
        StandaloneContext ikeContext = new StandaloneContext(context);
        if (!ikeContext.getPackageManager().hasSystemFeature("android.software.ipsec_tunnels")) {
            android.util.Log.i("QuarkImsBoot", "IMS_IWLAN_ERROR_HINT=TUNNEL_FEATURE_UNAVAILABLE");
            return 7;
        }
        ConnectivityManager connectivity = context.getSystemService(ConnectivityManager.class);
        Network wifi = null;
        InetAddress local = null;
        for (Network network : connectivity.getAllNetworks()) {
            if (!usableWifi(connectivity, network)) continue;
            LinkProperties link = connectivity.getLinkProperties(network);
            if (link == null) continue;
            for (LinkAddress address : link.getLinkAddresses()) {
                InetAddress ip = address.getAddress();
                if (ip instanceof Inet4Address && !ip.isLinkLocalAddress() && !ip.isLoopbackAddress()) {
                    wifi = network;
                    local = ip;
                    break;
                }
            }
            if (wifi != null) break;
        }
        if (wifi == null) {
            System.out.println("WIFI_IPV4_AVAILABLE=0");
            return 3;
        }
        int select = 1;
        java.util.LinkedHashSet<InetAddress> endpoints = new java.util.LinkedHashSet<>();
        for (InetAddress candidate : wifi.getAllByName(epdg))
            if (candidate instanceof Inet4Address) endpoints.add(candidate);
        InetAddress peer = endpoints.size() >= select
                ? new java.util.ArrayList<>(endpoints).get(select - 1) : null;
        System.out.println("EPDG_IPV4_SELECTED_INDEX=" + select);
        if (peer == null) {
            System.out.println("EPDG_IPV4_AVAILABLE=0");
            return 4;
        }
        System.out.println("EPDG_IPV4_AVAILABLE=1");
        String eapType = "android.net.eap.EapSessionConfig";
        Object eap = make(Class.forName(eapType + "$Builder"), NO_TYPES);
        invoke(eap, "setEapIdentity", new Class<?>[]{byte[].class}, nai.getBytes(US_ASCII));
        invoke(eap, "setEapAkaConfig", new Class<?>[]{int.class,int.class}, subId, 2);
        Object builder = make(ike("IkeSessionParams$Builder"), new Class<?>[]{Context.class}, context);
        invoke(builder, "setServerHostname", new Class<?>[]{String.class}, peer.getHostAddress());
        invoke(builder, "setNetwork", new Class<?>[]{Network.class}, wifi);
        Class<?> ident = ike("IkeIdentification");
        invoke(builder, "setLocalIdentification", new Class<?>[]{ident},
                make(ike("IkeRfc822AddrIdentification"), new Class<?>[]{String.class}, nai));
        invoke(builder, "setRemoteIdentification", new Class<?>[]{ident},
                make(ike("IkeFqdnIdentification"), new Class<?>[]{String.class}, "ims"));
        invoke(builder, "setAuthEap", new Class<?>[]{X509Certificate.class,Class.forName(eapType)}, null, get(eap,"build"));
        number(builder, "addIkeOption", field("IkeSessionParams", "IKE_OPTION_EAP_ONLY_AUTH"));
        number(builder, "addIkeOption", field("IkeSessionParams", "IKE_OPTION_ACCEPT_ANY_REMOTE_ID"));
        invoke(builder, "setRetransmissionTimeoutsMillis", new Class<?>[]{int[].class}, new int[]{750,1500,3000,6000});
        invoke(builder, "addSaProposal", new Class<?>[]{ike("IkeSaProposal")}, proposal("IkeSaProposal", true));
        for (int family : new int[]{2,10}) number(builder, "addPcscfServerRequest", family);
        Object childBuilder = make(ike("TunnelModeChildSessionParams$Builder"), NO_TYPES);
        invoke(childBuilder,"addSaProposal",new Class<?>[]{ike("ChildSaProposal")},proposal("ChildSaProposal",false));
        for (int family : new int[]{2,10}) number(childBuilder, "addInternalAddressRequest", family);
        Object ikeParams = get(builder,"build"), childParams = get(childBuilder,"build");

        Object tunnel = null;
        try {
            Object ipsec = ikeContext.getSystemService("ipsec");
            tunnel = invoke(ipsec,"createIpSecTunnelInterface",
                    new Class<?>[]{InetAddress.class,InetAddress.class,Network.class},local,peer,wifi);
            System.out.println("NETD_VTI_CREATED=1");
        } catch (Exception error) {
            logIkeFailure(error);
            System.out.println("IMS_IWLAN_NETD_TUNNEL_UNAVAILABLE=1");
        }
        Object session = null;
        ExecutorService executor = Executors.newSingleThreadExecutor();
        CountDownLatch result = new CountDownLatch(1);
        AtomicInteger stage = new AtomicInteger();
        java.util.concurrent.atomic.AtomicBoolean lost = new java.util.concurrent.atomic.AtomicBoolean();
        java.util.concurrent.atomic.AtomicReference<List<?>> proxies = new java.util.concurrent.atomic.AtomicReference<>();
        java.util.concurrent.atomic.AtomicReference<List<?>> addresses = new java.util.concurrent.atomic.AtomicReference<>();
        try {
            Class<?> ikcb = ike("IkeSessionCallback"), chcb = ike("ChildSessionCallback");
            Object first = newCallback(ikcb,(proxy,method,values) -> {
                switch (method.getName()) {
                    case "onOpened":
                        System.out.println("IKE_AUTHENTICATED=1");
                        try { proxies.set((List<?>) get(values[0],"getPcscfServers")); }
                        catch (Exception error) { lost.set(true); }
                        stage.compareAndSet(0,1);
                        break;
                    case "onClosedExceptionally":
                        logIkeFailure((Throwable) values[0]);
                        lost.set(true); result.countDown(); break;
                    case "onClosed":
                        lost.set(true); result.countDown(); break;
                    case "hashCode": return System.identityHashCode(proxy);
                    case "equals": return proxy == values[0];
                    case "toString": return "IkeProbeCallback";
                    default: break;
                }
                return null;
            });
            Object second = newCallback(chcb,(proxy,method,values) -> {
                switch (method.getName()) {
                    case "onOpened":
                        System.out.println("CHILD_SA_OPEN=1");
                        try { addresses.set((List<?>) get(values[0],"getInternalAddresses")); }
                        catch (Exception error) { lost.set(true); }
                        stage.set(2); result.countDown(); break;
                    case "onClosedExceptionally":
                        logIkeFailure((Throwable) values[0]);
                        lost.set(true); result.countDown(); break;
                    case "onClosed":
                        lost.set(true); result.countDown(); break;
                    case "hashCode": return System.identityHashCode(proxy);
                    case "equals": return proxy == values[0];
                    case "toString": return "ChildProbeCallback";
                    default: break;
                }
                return null;
            });
            session = make(ike("IkeSession"),new Class<?>[]{Context.class,ike("IkeSessionParams"),
                ike("ChildSessionParams"),Executor.class,ikcb,chcb},
                ikeContext,ikeParams,childParams,executor,first,second);
            System.out.println("IKE_STARTED=1");
            if (!result.await(26,TimeUnit.SECONDS)) System.out.println("IKE_PROBE_TIMEOUT=1");
            if (lost.get() || stage.get()!=2 || proxies.get()==null || addresses.get()==null) return 5;
            InetAddress proxyAddress = null;
            InetAddress internal = null;
            for (Object address : proxies.get()) {
                if (address instanceof Inet6Address && !((InetAddress) address).isLinkLocalAddress()) {
                    proxyAddress = (InetAddress) address;
                    break;
                }
            }
            for (Object address : addresses.get()) {
                if (address instanceof LinkAddress &&
                        ((LinkAddress) address).getAddress() instanceof Inet6Address &&
                        !((LinkAddress) address).getAddress().isLinkLocalAddress()) {
                    internal = ((LinkAddress) address).getAddress();
                    break;
                }
            }
            if (internal == null || proxyAddress == null) return 6;
            LinkProperties wifiLink = connectivity.getLinkProperties(wifi);
            if (wifiLink == null) return 7;
            try (QuarkIwlanTunnel data = QuarkIwlanTunnel.open(local, peer, internal, wifiLink.getInterfaceName())) {
                java.util.concurrent.ScheduledExecutorService watch =
                        Executors.newSingleThreadScheduledExecutor();
                try {
                    final Network authenticatedWifi = wifi;
                    watch.scheduleWithFixedDelay(() -> {
                        NetworkCapabilities caps = connectivity.getNetworkCapabilities(authenticatedWifi);
                        if (caps == null || !caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)
                                || !hasVoiceGrant(subId) || !data.stillActive()) lost.set(true);
                    }, 2, 3, TimeUnit.SECONDS);
                    System.out.println("IMS_IWLAN_BEARER_READY=1");
                    return QuarkUsimRegister.registerIwlan(context, internal, proxyAddress,
                            wifiLink.getInterfaceName(), lost, identity.group(1),
                            "ims." + realm + ".3gppnetwork.org",
                            QuarkUsimRegister.gsmaInstance(deviceId), data);
                } finally {
                    watch.shutdownNow();
                }
            }
        } finally {
            final Object oldSession = session;
            final Object oldTunnel = tunnel;
            Thread release = new Thread(() -> {
                try {
                    if (oldSession != null) {
                        try { get(oldSession, "close"); }
                        finally { get(oldSession, "kill"); }
                    }
                } catch (Exception ignored) {
                    System.out.println("IMS_IWLAN_IKE_CLOSE_FAILED=1");
                } finally {
                    try {
                        if (oldTunnel != null) ((AutoCloseable) oldTunnel).close();
                    } catch (Exception ignored) {
                        System.out.println("IMS_IWLAN_NETD_CLOSE_FAILED=1");
                    }
                }
            }, "quark-iwlan-release");
            release.setDaemon(true);
            release.start();
            release.join(3000);
            if (release.isAlive()) System.out.println("IMS_IWLAN_RELEASE_DEFERRED=1");
            executor.shutdownNow();
        }
    }
}
