package org.quark.imsdiagnostic;

import android.os.Bundle;
import android.telephony.ims.ImsCallProfile;
import android.telephony.ims.ImsCallSessionListener;
import android.telephony.ims.ImsReasonInfo;
import android.telephony.ims.ImsStreamMediaProfile;
import android.telephony.ims.feature.MmTelFeature;
import android.telephony.ims.stub.ImsCallSessionImplBase;
import android.util.Log;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.function.Consumer;
import static org.quark.imsdiagnostic.QuarkImsRegistration.CallState;
import static org.quark.imsdiagnostic.QuarkImsRegistration.CallDirection;
import static org.quark.imsdiagnostic.QuarkImsRegistration.CallState.*;

final class QuarkImsCallFeature extends MmTelFeature {
    private static final String TAG = "QuarkImsCallFeature";
    private static final int RIL_RADIO_LTE = 14;
    interface Transport {
        // Deliver results on the same executor that feeds call snapshots.
        void send(int request, byte[] payload, Consumer<Boolean> result);
    }
    private final Transport transport;
    private boolean voiceAvailable;

    QuarkImsCallFeature(Transport transport) {
        this.transport = transport;
    }

    static QuarkImsCallFeature readOnly() {
        return new QuarkImsCallFeature(null);
    }

    synchronized void updateVoiceCapability(QuarkImsRegistration.Snapshot registration,
            QuarkImsRegistration.VoiceStatus status, boolean transportReady) {
        boolean available = transport != null && transportReady && registration != null
                && registration.state == QuarkImsRegistration.REGISTERED
                && registration.radioTech == RIL_RADIO_LTE
                && status == QuarkImsRegistration.VoiceStatus.ENABLED;
        if (available == voiceAvailable) {
            return;
        }
        voiceAvailable = available;
        MmTelCapabilities capabilities = new MmTelCapabilities();
        if (available) {
            capabilities.addCapabilities(MmTelCapabilities.CAPABILITY_TYPE_VOICE);
        }
        notifyCapabilitiesStatusChanged(capabilities);
    }

    void setSimulationReady(boolean ready) {
        if (transport == null) {
            throw new IllegalStateException("Simulation requires an isolated transport");
        }
        setFeatureState(ready ? STATE_READY : STATE_UNAVAILABLE);
    }
    final QuarkImsCallRouter router = new QuarkImsCallRouter();
    private final Set<Long> previous = new HashSet<>();
    private Session pending;
    private boolean ambiguous;
    private boolean accepted;
    private final Map<Long, CallState> currentCalls = new HashMap<>();
    private final Map<Long, CallDirection> currentDirections = new HashMap<>();
    private final Map<Long, Session> announcedIncoming = new HashMap<>();

    @Override public ImsCallSessionImplBase createCallSession(ImsCallProfile profile) {
        return transport != null ? new Session(this, profile) : null;
    }

    void queue(Session session, String address) {
        if (pending != null) {
            throw new IllegalStateException("A dial is already pending");
        }
        pending = session;
        ambiguous = false;
        accepted = false;
        session.baseline = new HashSet<>(previous);
        byte[] number = address.getBytes(StandardCharsets.US_ASCII);
        if (number.length == 0 || number.length > 127) {
            failPending(session);
            return;
        }
        // Dial.address plus CallDetails with voice type and packet-switched domain.
        ByteBuffer payload = ByteBuffer.allocate(number.length + 8);
        payload.put((byte)10).put((byte)number.length).put(number)
                .put(new byte[]{26, 4, 8, 0, 16, 2});
        transport.send(2, payload.array(), success -> reply(session, success));
    }

    private void reply(Session session, boolean success) {
        if (pending == session) {
            if (success) {
                accepted = true;
            } else {
                failPending(session);
            }
        }
    }

    void failPending(Session session) {
        if (pending == session) {
            pending = null;
            session.listener.callSessionInitiatedFailed(new ImsReasonInfo(
                    ImsReasonInfo.CODE_UNSPECIFIED, 0, null));
        }
    }

    synchronized void update(QuarkImsRegistration.CallListSnapshot snapshot) {
        Map<Long, CallState> calls = snapshot.states;
        currentCalls.clear();
        currentCalls.putAll(calls);
        currentDirections.clear();
        currentDirections.putAll(snapshot.directions);
        router.update(calls);
        announcedIncoming.keySet().removeIf(index ->
                !calls.containsKey(index) || calls.get(index) == END);
        if (pending != null && !ambiguous) {
            Long candidate = null;
            for (Map.Entry<Long, CallDirection> entry : snapshot.directions.entrySet()) {
                if (entry.getValue() != CallDirection.OUTGOING) {
                    continue;
                }
                long index = entry.getKey();
                CallState state = calls.get(index);
                if (pending.baseline.contains(index)
                        || (state != DIALING && state != ALERTING && state != ACTIVE)) {
                    continue;
                }
                if (candidate != null) {
                    ambiguous = true;
                    break;
                }
                candidate = index;
            }
            if (candidate != null && !ambiguous && accepted) {
                Session session = pending;
                pending = null;
                session.index = candidate;
                session.transition = new QuarkImsCallTransition(
                        session.listener, session.profile, true);
                router.bind(candidate, session.transition, calls.get(candidate));
            }
        }
        previous.clear();
        previous.addAll(calls.keySet());
    }

    void cancelPending() {
        pending = null;
    }

    void bindIncoming(Session session, long index) {
        CallState state = currentCalls.get(index);
        if (transport == null || (state != INCOMING && state != WAITING)
                || currentDirections.get(index) != CallDirection.INCOMING) {
            throw new IllegalStateException("Expected an observed incoming call");
        }
        session.transition = new QuarkImsCallTransition(session.listener, session.profile,
                false);
        router.bind(index, session.transition, state);
        session.index = index;
    }

    Session publishIncoming(long index, ImsCallProfile profile) {
        Session session;
        synchronized (this) {
            if (transport == null || !isRinging(index)
                    || currentDirections.get(index) != CallDirection.INCOMING
                    || announcedIncoming.containsKey(index)) {
                return null;
            }
            session = new Session(this, profile);
            session.announcedIndex = index;
            announcedIncoming.put(index, session);
        }
        try {
            notifyIncomingCall(session, new Bundle());
        } catch (RuntimeException e) {
            synchronized (this) {
                announcedIncoming.remove(index, session);
            }
            throw e;
        }
        return session;
    }

    synchronized void answer(Session session, int callType) {
        if (callType != ImsCallProfile.CALL_TYPE_VOICE
                || !router.owns(session.index, session.transition) || !isRinging(session.index)
                || currentDirections.get(session.index) != CallDirection.INCOMING) {
            return;
        }
        for (long index : currentCalls.keySet()) {
            if (index != session.index && isRinging(index)) {
                return;
            }
        }
        // Legacy Answer contains call type and no connection index.
        sendControl(session, 3, new byte[]{8, 0});
    }

    private boolean isRinging(Long index) {
        CallState state = currentCalls.get(index);
        return state == INCOMING || state == WAITING;
    }

    synchronized void hangup(Session session) {
        CallState state = currentCalls.get(session.index);
        if (router.owns(session.index, session.transition) && state != null && state != END) {
            byte[] payload = ByteBuffer.allocate(5).order(ByteOrder.LITTLE_ENDIAN)
                    .put((byte)13).putInt(session.index.intValue()).array();
            sendControl(session, 4, payload);
        }
    }

    synchronized void rejectIncoming(Session session) {
        if (router.owns(session.index, session.transition) && isRinging(session.index)) {
            hangup(session);
        }
    }

    private void sendControl(Session session, int request, byte[] payload) {
        if (session.controlPending) {
            return;
        }
        session.controlPending = true;
        transport.send(request, payload, success -> {
            synchronized (this) {
                session.controlPending = false;
                if (!success && router.owns(session.index, session.transition)) {
                    Log.w(TAG, "RIL rejected call control request " + request);
                }
            }
        });
    }

    static final class Session extends ImsCallSessionImplBase {
        final QuarkImsCallFeature owner;
        final ImsCallProfile profile;
        ImsCallSessionListener listener;
        Set<Long> baseline;
        Long index;
        Long announcedIndex;
        boolean controlPending;
        QuarkImsCallTransition transition;

        Session(QuarkImsCallFeature owner, ImsCallProfile profile) {
            this.owner = owner;
            this.profile = profile;
        }

        @Override public void setListener(ImsCallSessionListener listener) {
            synchronized (owner) {
                this.listener = listener;
                if (listener != null && transition == null && announcedIndex != null
                        && owner.announcedIncoming.get(announcedIndex) == this
                        && owner.isRinging(announcedIndex)) {
                    owner.bindIncoming(this, announcedIndex);
                }
            }
        }

        @Override public ImsCallProfile getCallProfile() {
            return profile;
        }

        @Override public String getCallId() {
            synchronized (owner) {
                Long id = index != null ? index : announcedIndex;
                return id != null ? Long.toString(id) : "";
            }
        }

        @Override public void start(String address, ImsCallProfile ignoredProfile) {
            if (listener == null || baseline != null) {
                throw new IllegalStateException("Invalid session start");
            }
            owner.queue(this, address);
        }

        @Override public void accept(int callType, ImsStreamMediaProfile ignored) {
            owner.answer(this, callType);
        }

        @Override public void terminate(int reason) {
            owner.hangup(this);
        }

        @Override public void reject(int reason) {
            owner.rejectIncoming(this);
        }
    }
}
