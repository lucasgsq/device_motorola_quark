package org.quark.imsdiagnostic;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.TelephonyNetworkSpecifier;
import android.telephony.SubscriptionManager;
import android.telephony.TelephonyManager;
import android.util.Log;

import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.ScheduledThreadPoolExecutor;

/** Diagnostic LTE activation for one TIM subscription. State runs on the IMS worker. */
final class QuarkImsManagedActivation {
    private static final String TAG = "QuarkImsDiagnostic";
    private static final String TIM = "72402";
    private final ConnectivityManager connectivity;
    private final TelephonyManager telephony;
    private final ScheduledThreadPoolExecutor worker;
    private final Runnable activate;
    private ConnectivityManager.NetworkCallback callback;
    private Network current;
    private boolean attempted;

    QuarkImsManagedActivation(Context context, ScheduledThreadPoolExecutor worker,
            Runnable activate) {
        connectivity = context.getSystemService(ConnectivityManager.class);
        telephony = context.getSystemService(TelephonyManager.class);
        this.worker = worker;
        this.activate = activate;
    }

    void start(int slotId) {
        if (callback != null || connectivity == null || telephony == null) return;
        int[] ids = SubscriptionManager.getSubId(slotId);
        if (ids == null || ids.length != 1
                || !SubscriptionManager.isValidSubscriptionId(ids[0])) return;
        int subId = ids[0];
        TelephonyManager sim = telephony.createForSubscriptionId(subId);
        try {
            if (!TIM.equals(sim.getSimOperator())) return;
            NetworkRequest request = new NetworkRequest.Builder()
                    .addTransportType(NetworkCapabilities.TRANSPORT_CELLULAR)
                    .addCapability(NetworkCapabilities.NET_CAPABILITY_IMS)
                    .removeCapability(NetworkCapabilities.NET_CAPABILITY_NOT_RESTRICTED)
                    .setNetworkSpecifier(new TelephonyNetworkSpecifier.Builder()
                            .setSubscriptionId(subId).build())
                    .build();
            callback = new ConnectivityManager.NetworkCallback() {
                @Override public void onAvailable(Network network) {
                    post(() -> {
                        if (callback == this && !network.equals(current)) {
                            current = network;
                            attempted = false;
                        }
                    });
                }

                @Override public void onLinkPropertiesChanged(Network network,
                        LinkProperties properties) {
                    int count = properties.getPcscfServers().size();
                    post(() -> {
                        if (callback != this || !network.equals(current) || attempted
                                || count == 0) return;
                        try {
                            if (sim.getDataNetworkType() != TelephonyManager.NETWORK_TYPE_LTE
                                    || !TIM.equals(sim.getSimOperator())) return;
                        } catch (SecurityException e) {
                            Log.w(TAG, "Managed IMS LTE check denied", e);
                            stop();
                            return;
                        }
                        attempted = true;
                        Log.i(TAG, "Managed IMS network ready, P-CSCF count=" + count);
                        activate.run();
                    });
                }

                @Override public void onLost(Network network) {
                    post(() -> {
                        if (callback == this && network.equals(current)) {
                            current = null;
                            attempted = false;
                        }
                    });
                }
            };
            connectivity.requestNetwork(request, callback);
            Log.i(TAG, "Managed IMS cellular network requested");
        } catch (SecurityException | IllegalArgumentException e) {
            Log.w(TAG, "Managed IMS network request rejected", e);
            stop();
        }
    }

    void stop() {
        ConnectivityManager.NetworkCallback registered = callback;
        callback = null;
        current = null;
        attempted = false;
        if (registered != null) {
            try {
                connectivity.unregisterNetworkCallback(registered);
            } catch (IllegalArgumentException e) {
                Log.d(TAG, "Managed IMS callback already released");
            }
        }
    }

    private void post(Runnable action) {
        try {
            worker.execute(action);
        } catch (RejectedExecutionException ignored) {
            // A pending network callback can arrive as the service shuts down.
        }
    }
}
