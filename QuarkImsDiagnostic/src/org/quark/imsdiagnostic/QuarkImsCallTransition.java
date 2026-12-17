package org.quark.imsdiagnostic;

import android.telephony.ims.ImsCallProfile;
import android.telephony.ims.ImsCallSessionListener;
import android.telephony.ims.ImsReasonInfo;

final class QuarkImsCallTransition {
    private final ImsCallSessionListener listener;
    private final ImsCallProfile profile;
    private final boolean outgoing;
    private QuarkImsRegistration.CallState previous;
    private boolean progressed;
    private boolean connected;
    private boolean ended;

    QuarkImsCallTransition(ImsCallSessionListener listener, ImsCallProfile profile,
            boolean outgoing) {
        this.listener = listener;
        this.profile = profile;
        this.outgoing = outgoing;
    }

    void update(QuarkImsRegistration.CallState state) {
        if (ended || state == previous) {
            return;
        }
        QuarkImsRegistration.CallState before = previous;
        previous = state;
        switch (state) {
            case ALERTING:
                if (outgoing && !connected) {
                    progressed = true;
                    listener.callSessionProgressing(profile.getMediaProfile());
                }
                break;
            case ACTIVE:
                if (!connected) {
                    connected = true;
                    listener.callSessionInitiated(profile);
                } else if (before == QuarkImsRegistration.CallState.HOLDING) {
                    listener.callSessionResumed(profile);
                }
                break;
            case HOLDING:
                if (connected) {
                    listener.callSessionHeld(profile);
                }
                break;
            case END:
                ended = true;
                ImsReasonInfo reason = new ImsReasonInfo(
                        ImsReasonInfo.CODE_UNSPECIFIED, 0, null);
                // Android clears its pending outgoing call when progress is reported.
                if (outgoing && !progressed && !connected) {
                    listener.callSessionInitiatedFailed(reason);
                } else {
                    listener.callSessionTerminated(reason);
                }
                break;
            default:
                break;
        }
    }
}
