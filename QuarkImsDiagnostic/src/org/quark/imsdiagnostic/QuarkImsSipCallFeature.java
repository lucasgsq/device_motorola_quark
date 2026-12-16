package org.quark.imsdiagnostic;

import android.os.Bundle;
import android.content.Context;
import android.telephony.ims.ImsCallProfile;
import android.telephony.ims.ImsCallSessionListener;
import android.telephony.ims.ImsReasonInfo;
import android.telephony.ims.ImsStreamMediaProfile;
import android.telephony.ims.feature.CapabilityChangeRequest;
import android.telephony.ims.feature.MmTelFeature;
import android.telephony.ims.stub.ImsRegistrationImplBase;
import android.util.Log;
import android.telephony.ims.stub.ImsCallSessionImplBase;

import java.io.IOException;
import java.util.concurrent.Executor;
import java.util.concurrent.RejectedExecutionException;

/** Android call sessions backed by the active userspace SIP and media transport. */
final class QuarkImsSipCallFeature extends MmTelFeature {
    private static final String TAG = "QuarkImsDiagnostic";
    private final Executor worker;
    private final Context context;
    private volatile boolean voiceEnabled;
    private volatile boolean iwlanVoiceEnabled;
    private volatile boolean voiceReady;
    private boolean featureAttached;
    private boolean backendReady;
    private Session current;

    QuarkImsSipCallFeature(Executor worker, Context context) {
        this.worker = worker;
        this.context = context;
    }

    void poll(boolean registered) {
        QuarkImsOutgoingCallChannel.Snapshot snapshot = null;
        if (registered || current != null) {
            try {
                snapshot = QuarkImsOutgoingCallChannel.read();
            } catch (IOException unavailable) {
                // A vanished backend cannot keep a call active.
            }
        }
        backendReady = registered && snapshot != null && snapshot.ready();
        publishVoiceAvailability();
        if (current == null && voiceReady && snapshot.state == QuarkImsOutgoingCallChannel.State.INCOMING) {
            Session session = new Session(new ImsCallProfile(ImsCallProfile.SERVICE_TYPE_NORMAL,
                    ImsCallProfile.CALL_TYPE_VOICE));
            session.incoming = true;
            session.backendId = snapshot.callId;
            try {
                String caller = QuarkImsOutgoingCallChannel.readCallerId(session.backendId);
                if (caller != null) {
                    session.profile.setCallExtra(ImsCallProfile.EXTRA_OI, caller);
                    session.profile.setCallExtraInt(ImsCallProfile.EXTRA_OIR,
                            ImsCallProfile.OIR_PRESENTATION_NOT_RESTRICTED);
                }
            } catch (IOException unavailable) {
                // Caller ID is optional. The framework still receives the call.
            }
            current = session;
            try {
                notifyIncomingCall(session, new Bundle());
            } catch (RuntimeException unavailable) {
                tryHangup(session.backendId);
                finish();
                return;
            }
        }
        if (current == null) return;
        if (!registered || snapshot == null || snapshot.callId != current.backendId) {
            if (snapshot != null && snapshot.callId == current.backendId) tryHangup(current.backendId);
            finish();
            return;
        }
        if (current.transition == null && current.listener != null) {
            current.transition = new QuarkImsCallTransition(current.listener, current.profile,
                    !current.incoming);
        }
        if (snapshot.state == QuarkImsOutgoingCallChannel.State.FAILED
                || snapshot.state == QuarkImsOutgoingCallChannel.State.ENDED) {
            finish();
            return;
        }
        if (current.transition == null) return;
        switch (snapshot.state) {
            case DIALING:
                current.transition.update(QuarkImsRegistration.CallState.DIALING);
                break;
            case RINGING:
                current.profile.getMediaProfile().mAudioDirection =
                        ImsStreamMediaProfile.DIRECTION_INACTIVE;
                current.transition.update(QuarkImsRegistration.CallState.ALERTING);
                break;
            case ACTIVE:
                current.profile.getMediaProfile().mAudioDirection =
                        ImsStreamMediaProfile.DIRECTION_SEND_RECEIVE;
                if (!current.endRequested && current.capture == null)
                    current.capture = new QuarkImsMicChannel.Capture(context, current.backendId);
                current.transition.update(QuarkImsRegistration.CallState.ACTIVE);
                break;
            default:
                break;
        }
    }

    void prepareForBinding() {
        setFeatureState(STATE_READY);
        Log.i(TAG, "IMS_MMTEL_BINDER_READY=1");
    }

    @Override public void onFeatureReady() {
        worker.execute(new Runnable() {
            @Override public void run() {
                featureAttached = true;
                Log.i(TAG, "IMS_MMTEL_LISTENER_ATTACHED=1");
                publishVoiceAvailability();
            }
        });
    }

    @Override public void onFeatureRemoved() {
        setFeatureState(STATE_UNAVAILABLE);
        worker.execute(new Runnable() {
            @Override public void run() {
                if (current != null) finish();
                featureAttached = false;
                voiceEnabled = false;
                iwlanVoiceEnabled = false;
                backendReady = false;
                publishVoiceAvailability();
            }
        });
    }

    boolean isLteVoiceRequested() {
        return featureAttached && voiceEnabled;
    }

    @Override public boolean queryCapabilityConfiguration(int capability, int radioTech) {
        return supportsVoice(capability, radioTech) && (radioTech ==
                ImsRegistrationImplBase.REGISTRATION_TECH_IWLAN ? iwlanVoiceEnabled : voiceEnabled);
    }

    @Override public void changeEnabledCapabilities(CapabilityChangeRequest request,
            CapabilityCallbackProxy callback) {
        worker.execute(new Runnable() {
            @Override public void run() {
                for (CapabilityChangeRequest.CapabilityPair pair : request.getCapabilitiesToDisable()) {
                    if (supportsVoice(pair.getCapability(), pair.getRadioTech())) setVoice(pair.getRadioTech(), false);
                }
                for (CapabilityChangeRequest.CapabilityPair pair : request.getCapabilitiesToEnable()) {
                    if (supportsVoice(pair.getCapability(), pair.getRadioTech())) {
                        setVoice(pair.getRadioTech(), true);
                    } else if (callback != null) {
                        callback.onChangeCapabilityConfigurationError(pair.getCapability(),
                                pair.getRadioTech(), CAPABILITY_ERROR_GENERIC);
                    }
                }
                Log.i(TAG, "IMS_LTE_VOICE_CONFIGURED=" + (voiceEnabled ? 1 : 0));
                publishVoiceAvailability();
            }
        });
    }

    private static boolean supportsVoice(int capability, int radioTech) {
        return capability == MmTelCapabilities.CAPABILITY_TYPE_VOICE
                && (radioTech == ImsRegistrationImplBase.REGISTRATION_TECH_LTE
                    || radioTech == ImsRegistrationImplBase.REGISTRATION_TECH_IWLAN);
    }

    boolean isIwlanVoiceRequested() { return featureAttached && iwlanVoiceEnabled; }

    private void setVoice(int radioTech, boolean enabled) {
        if (radioTech == ImsRegistrationImplBase.REGISTRATION_TECH_IWLAN) iwlanVoiceEnabled = enabled;
        else voiceEnabled = enabled;
    }

    private void publishVoiceAvailability() {
        boolean available = featureAttached && (voiceEnabled || iwlanVoiceEnabled) && backendReady;
        if (voiceReady == available) return;
        voiceReady = available;
        MmTelCapabilities capabilities = new MmTelCapabilities();
        if (available) capabilities.addCapabilities(MmTelCapabilities.CAPABILITY_TYPE_VOICE);
        notifyCapabilitiesStatusChanged(capabilities);
        Log.i(TAG, "IMS_LTE_VOICE_AVAILABLE=" + (available ? 1 : 0));
    }

    @Override public ImsCallProfile createCallProfile(int serviceType, int callType) {
        if (!voiceReady || serviceType != ImsCallProfile.SERVICE_TYPE_NORMAL
                || callType != ImsCallProfile.CALL_TYPE_VOICE) return null;
        return new ImsCallProfile(serviceType, callType);
    }

    @Override public ImsCallSessionImplBase createCallSession(ImsCallProfile profile) {
        if (!voiceReady || profile == null || profile.getCallType() != ImsCallProfile.CALL_TYPE_VOICE
                || profile.getServiceType() == ImsCallProfile.SERVICE_TYPE_EMERGENCY)
            return null;
        return new Session(profile);
    }

    private void start(Session session, String address) {
        if (session.incoming || session.completed || session.listener == null) return;
        if (session.backendId != 0) return;
        if (!voiceReady || current != null || !QuarkImsOutgoingCallChannel.validDestination(address)) {
            session.fail();
            return;
        }
        try {
            session.backendId = QuarkImsOutgoingCallChannel.dial(address);
        } catch (IOException unavailable) {
            session.backendId = 0;
        }
        if (session.backendId == 0) {
            session.fail();
            return;
        }
        current = session;
        current.transition = new QuarkImsCallTransition(session.listener, session.profile, true);
        current.transition.update(QuarkImsRegistration.CallState.DIALING);
    }

    private void terminate(Session session) {
        if (current != session || session.completed || session.endRequested) return;
        session.endRequested = tryHangup(session.backendId);
        if (session.capture != null) session.capture.close();
    }

    private boolean tryHangup(long callId) {
        try {
            return QuarkImsOutgoingCallChannel.hangup(callId);
        } catch (IOException unavailable) {
            return false;
        }
    }

    private void finish() {
        Session ended = current;
        current = null;
        ended.completed = true;
        if (ended.capture != null) ended.capture.close();
        if (ended.transition != null) ended.transition.update(QuarkImsRegistration.CallState.END);
    }

    private final class Session extends ImsCallSessionImplBase {
        private final ImsCallProfile profile;
        private volatile ImsCallSessionListener listener;
        private volatile long backendId;
        private volatile boolean completed;
        private boolean incoming;
        private boolean endRequested;
        private QuarkImsMicChannel.Capture capture;
        private volatile QuarkImsCallTransition transition;

        Session(ImsCallProfile profile) {
            this.profile = profile;
        }

        @Override public void setListener(ImsCallSessionListener listener) {
            this.listener = listener;
            if (incoming && completed && transition == null && listener != null) {
                try {
                    worker.execute(new Runnable() {
                        @Override public void run() {
                            if (transition != null) return;
                            transition = new QuarkImsCallTransition(listener, profile, false);
                            transition.update(QuarkImsRegistration.CallState.END);
                        }
                    });
                } catch (RejectedExecutionException shutdown) {
                    // The framework will release the session with the service.
                }
            }
        }

        @Override public ImsCallProfile getCallProfile() {
            return profile;
        }

        @Override public String getCallId() {
            long currentId = backendId;
            return currentId == 0 ? "" : Long.toString(currentId);
        }

        @Override public void start(final String address, ImsCallProfile ignored) {
            try {
                worker.execute(new Runnable() {
                    @Override public void run() { QuarkImsSipCallFeature.this.start(Session.this, address); }
                });
            } catch (RejectedExecutionException shutdown) {
                fail();
            }
        }

        @Override public void accept(int callType, ImsStreamMediaProfile ignored) {
            try {
                worker.execute(new Runnable() {
                    @Override public void run() {
                        if (current != Session.this || completed || !incoming || endRequested) return;
                        try {
                            if (!QuarkImsOutgoingCallChannel.answer(backendId)) finish();
                        } catch (IOException unavailable) {
                            finish();
                        }
                    }
                });
            } catch (RejectedExecutionException shutdown) {
                // The session will close with the service.
            }
        }

        @Override public void reject(int reason) {
            terminate(reason);
        }

        @Override public void terminate(int reason) {
            try {
                worker.execute(new Runnable() {
                    @Override public void run() { QuarkImsSipCallFeature.this.terminate(Session.this); }
                });
            } catch (RejectedExecutionException shutdown) {
                // The registrar will release the dialog when the IMS lease is withdrawn.
            }
        }

        private void fail() {
            completed = true;
            ImsCallSessionListener attached = listener;
            if (attached != null) attached.callSessionInitiatedFailed(
                    new ImsReasonInfo(ImsReasonInfo.CODE_UNSPECIFIED, 0, null));
        }
    }
}
