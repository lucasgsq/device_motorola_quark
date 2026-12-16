package org.quark.imsdiagnostic;

import android.os.SystemClock;
import android.os.SystemProperties;
import android.telephony.ims.ImsReasonInfo;
import android.telephony.ims.ImsService;
import android.telephony.ims.feature.ImsFeature;
import android.telephony.ims.feature.MmTelFeature;
import android.telephony.ims.stub.ImsFeatureConfiguration;
import android.telephony.ims.stub.ImsRegistrationImplBase;
import android.util.Log;

import java.io.IOException;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.TimeUnit;

public final class QuarkImsService extends ImsService {
    private static final String TAG = "QuarkImsDiagnostic";
    private static final int RIL_RADIO_LTE = 14;
    private static final int RIL_RADIO_IWLAN = 19;
    private final ScheduledThreadPoolExecutor worker = new ScheduledThreadPoolExecutor(1);
    private final ImsRegistrationImplBase registration = new ImsRegistrationImplBase();
    private final QuarkImsCallFeature callFeature = QuarkImsCallFeature.readOnly();
    private final QuarkImsSipCallFeature sipCallFeature = new QuarkImsSipCallFeature(worker, this);
    private ScheduledFuture<?> monitor;
    private QuarkImsReadConnection connection;
    private long nextRefresh;
    private boolean refreshRequested;
    private boolean connectionFailed;
    private QuarkImsRegistration.Snapshot last;
    private QuarkImsRegistration.VoiceStatus lastVoice;
    private QuarkImsRegistration.CallListSnapshot lastCalls;

    @Override
    public ImsFeatureConfiguration querySupportedImsFeatures() {
        return new ImsFeatureConfiguration.Builder()
                .addFeature(0, ImsFeature.FEATURE_MMTEL)
                .build();
    }

    @Override
    public synchronized MmTelFeature createMmTelFeature(int slotId) {
        if (slotId != 0) {
            return null;
        }
        Log.i(TAG, "MMTEL bound for slot 0");
        if (monitor == null) {
            monitor = worker.scheduleWithFixedDelay(this::pollRil, 0, 500, TimeUnit.MILLISECONDS);
        }
        if (usesUserspaceRegistrar()) {
            sipCallFeature.prepareForBinding();
            return sipCallFeature;
        }
        return callFeature;
    }

    private boolean userspaceImsEnabled;

    private boolean usesUserspaceRegistrar() {
        return SystemProperties.getBoolean("ro.quark.ims.enabled", false);
    }

    private int registrarGrantSubId = -1;
    private long registrarGrantRefreshAt;
    private int registrarGrantAccess;
    private boolean registrarServiceDestroyed;

    private synchronized void updateRegistrarGrant(boolean allowed) {
        int subId = allowed && !registrarServiceDestroyed
                ? android.telephony.SubscriptionManager.getDefaultDataSubscriptionId() : -1;
        long now = SystemClock.elapsedRealtime();
        int access = subId < 0 ? 0 : (sipCallFeature.isLteVoiceRequested() ? 1 : 0)
                | (sipCallFeature.isIwlanVoiceRequested() ? 2 : 0);
        if (subId == registrarGrantSubId && access == registrarGrantAccess && now < registrarGrantRefreshAt) return;
        registrarGrantAccess = access;
        registrarGrantSubId = subId;
        registrarGrantRefreshAt = now + 2_000L;
        try {
            SystemProperties.set("sys.quark.ims.voice_grant", subId < 0 ? ""
                    : subId + ":" + (now + 10_000L) + ":" + access);
            if (subId < 0) registrarGrantRefreshAt = Long.MAX_VALUE;
        } catch (RuntimeException unavailable) {
            Log.w(TAG, "Could not publish IMS voice authorization", unavailable);
        }
    }

    private void pollUserspaceRegistrar() {
        updateRegistrarGrant(userspaceImsEnabled && (sipCallFeature.isLteVoiceRequested() || sipCallFeature.isIwlanVoiceRequested()));
        int state = QuarkImsRegistration.NOT_REGISTERED;
        int technology = RIL_RADIO_LTE;
        try {
            QuarkImsRegistrationFeed.Snapshot lease = userspaceImsEnabled ? QuarkImsRegistrationFeed.read() : null;
            int phase = lease == null ? QuarkImsRegistrationFeed.OFFLINE : lease.phase();
            if (lease != null) technology = lease.radioTechnology();
            if (phase == QuarkImsRegistrationFeed.REGISTERED) {
                state = QuarkImsRegistration.REGISTERED;
            } else if (phase == QuarkImsRegistrationFeed.REGISTERING) {
                state = QuarkImsRegistration.REGISTERING;
            }
        } catch (IOException unavailable) {
            // Expired or unavailable registration is withdrawn from the framework.
        }
        QuarkImsRegistration.Snapshot snapshot = new QuarkImsRegistration.Snapshot(state, technology);
        publishRegistration(snapshot);
        sipCallFeature.poll(state == QuarkImsRegistration.REGISTERED);
    }

    private void pollRil() {
        if (usesUserspaceRegistrar()) {
            pollUserspaceRegistrar();
            return;
        }
        long now = SystemClock.elapsedRealtime();
        try {
            if (connection == null) {
                if (now < nextRefresh) {
                    return;
                }
                connection = new QuarkImsReadConnection(this::onRilEvent);
                Log.i(TAG, "Persistent IMS read connection opened");
            }
            connection.readEvents();
            if (!refreshRequested && now < nextRefresh) {
                return;
            }
            refreshRequested = false;
            QuarkImsRegistration.Snapshot current = connection.queryRegistration();
            publishRegistration(current);
            readVoiceStatus(current);
            readCalls();
            if (connectionFailed) {
                connectionFailed = false;
                Log.i(TAG, "Persistent IMS read connection recovered");
            }
            nextRefresh = SystemClock.elapsedRealtime() + 5000;
        } catch (IOException e) {
            callFeature.updateVoiceCapability(null, QuarkImsRegistration.VoiceStatus.UNKNOWN,
                    false);
            if (!connectionFailed) {
                Log.w(TAG, "Persistent IMS read connection failed", e);
                connectionFailed = true;
            }
            closeConnection();
            nextRefresh = SystemClock.elapsedRealtime() + 5000;
        }
    }

    private void onRilEvent(int id) {
        switch (id) {
            case 201: // Call state changed.
            case 204: // IMS registration changed.
            case 210: // IMS service availability changed.
            case 213: // Radio state changed.
                Log.i(TAG, "IMS RIL event id=" + id);
                refreshRequested = true;
                break;
            default:
                break;
        }
    }

    private void readCalls() throws IOException {
        QuarkImsRegistration.CallListSnapshot calls = connection.queryCalls();
        callFeature.update(calls);
        if (lastCalls == null || !calls.states.equals(lastCalls.states)
                || !calls.directions.equals(lastCalls.directions)) {
            Log.i(TAG, "MMTEL observed RIL call states=" + calls.states
                    + " directions=" + calls.directions);
            lastCalls = calls;
        }
    }

    private void publishRegistration(QuarkImsRegistration.Snapshot current) {
        if (last != null && last.state == current.state && last.radioTech == current.radioTech) {
            return;
        }
        last = current;
        Log.i(TAG, "RIL registration state=" + current.state + " radioTech=" + current.radioTech);
        if (current.state == QuarkImsRegistration.NOT_REGISTERED) {
            registration.onDeregistered(new ImsReasonInfo(
                    ImsReasonInfo.CODE_UNSPECIFIED, 0, null));
            Log.i(TAG, "Published modem NOT_REGISTERED to Android IMS");
            return;
        }
        int access;
        if (current.radioTech == RIL_RADIO_LTE) {
            access = ImsRegistrationImplBase.REGISTRATION_TECH_LTE;
        } else if (current.radioTech == RIL_RADIO_IWLAN) {
            access = ImsRegistrationImplBase.REGISTRATION_TECH_IWLAN;
        } else {
            Log.i(TAG, "No supported radio technology in modem registration report");
            return;
        }
        if (current.state == QuarkImsRegistration.REGISTERED) {
            registration.onRegistered(access);
        } else {
            registration.onRegistering(access);
        }
    }

    private void readVoiceStatus(QuarkImsRegistration.Snapshot current) throws IOException {
        QuarkImsRegistration.VoiceStatus status = connection.queryVoice(current);
        callFeature.updateVoiceCapability(current, status, false);
        if (status != lastVoice) {
            Log.i(TAG, "RIL voice status=" + status + " registration=" + current.state
                    + " radioTech=" + current.radioTech);
            lastVoice = status;
        }
    }

    private void closeConnection() {
        if (connection != null) {
            try {
                connection.close();
            } catch (IOException e) {
                Log.w(TAG, "Could not close IMS read connection", e);
            } finally {
                connection = null;
            }
        }
    }

    @Override
    public ImsRegistrationImplBase getRegistration(int slotId) {
        return slotId == 0 ? registration : null;
    }

    @Override
    public synchronized void onDestroy() {
        if (monitor != null) {
            monitor.cancel(false);
        }
        worker.setExecuteExistingDelayedTasksAfterShutdownPolicy(false);
        worker.execute(this::closeConnection);
        worker.execute(this::stopManagedActivation);
        worker.shutdown();
        synchronized (this) {
            registrarServiceDestroyed = true;
            if (usesUserspaceRegistrar()) updateRegistrarGrant(false);
        }
        super.onDestroy();
    }

    private QuarkImsManagedActivation managedActivation;

    @Override public void enableIms(int slotId) {
        if (usesUserspaceRegistrar()) {
            if (slotId == 0) {
                worker.execute(() -> {
                    closeConnection();
                    userspaceImsEnabled = true;
                });
            }
            return;
        }
        if (slotId != 0 || !SystemProperties.getBoolean("ro.debuggable", false)
                || !SystemProperties.getBoolean("debug.quark.ims_managed_activation", false)) {
            return;
        }
        worker.execute(() -> {
            if (managedActivation == null) {
                managedActivation = new QuarkImsManagedActivation(this, worker,
                        this::activateOnRil);
            }
            managedActivation.start(slotId);
        });
    }

    @Override public void disableIms(int slotId) {
        if (usesUserspaceRegistrar()) {
            if (slotId == 0) {
                worker.execute(() -> {
                    userspaceImsEnabled = false;
                    pollUserspaceRegistrar();
                });
            }
            return;
        }
        if (slotId == 0) worker.execute(this::stopManagedActivation);
    }

    private void stopManagedActivation() {
        if (managedActivation != null) managedActivation.stop();
    }

    private void activateOnRil() {
        try {
            if (connection == null) connection = new QuarkImsReadConnection(this::onRilEvent);
            connection.requestRegistration();
            refreshRequested = true;
            Log.i(TAG, "Managed IMS activation acknowledged by RIL");
        } catch (IOException e) {
            Log.w(TAG, "Managed IMS activation failed", e);
            closeConnection();
            nextRefresh = SystemClock.elapsedRealtime() + 5000;
        }
    }
}
