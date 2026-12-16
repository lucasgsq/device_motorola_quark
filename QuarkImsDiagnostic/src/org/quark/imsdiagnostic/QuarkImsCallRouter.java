package org.quark.imsdiagnostic;

import java.util.ArrayList;
import java.util.Map;
import java.util.TreeMap;
import static org.quark.imsdiagnostic.QuarkImsRegistration.CallState;

final class QuarkImsCallRouter {
    private final Map<Long, QuarkImsCallTransition> sessions = new TreeMap<>();

    void bind(long index, QuarkImsCallTransition session, CallState initialState) {
        if (initialState == null || initialState == CallState.END) {
            throw new IllegalArgumentException("Expected an observed ongoing call");
        }
        if (sessions.putIfAbsent(index, session) != null) {
            throw new IllegalStateException("RIL index already has a session");
        }
        session.update(initialState);
    }

    boolean owns(Long index, QuarkImsCallTransition session) {
        return index != null && session != null && sessions.get(index) == session;
    }

    // Accept only complete, successfully decoded GET_CURRENT_CALLS responses.
    void update(Map<Long, CallState> calls) {
        for (long index : new ArrayList<>(sessions.keySet())) {
            CallState state = calls.getOrDefault(index, CallState.END);
            QuarkImsCallTransition session = state == CallState.END
                    ? sessions.remove(index) : sessions.get(index);
            session.update(state);
        }
    }
}
