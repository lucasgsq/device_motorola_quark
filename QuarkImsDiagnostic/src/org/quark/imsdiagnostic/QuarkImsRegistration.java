package org.quark.imsdiagnostic;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

public final class QuarkImsRegistration {

    static final int REGISTERED = 1;
    static final int NOT_REGISTERED = 2;
    static final int REGISTERING = 3;

    enum VoiceStatus { UNKNOWN, DISABLED, ENABLED }
    enum CallState { ACTIVE, HOLDING, DIALING, ALERTING, INCOMING, WAITING, END }
    enum CallDirection { OUTGOING, INCOMING, UNKNOWN }

    static final class CallListSnapshot {
        final Map<Long, CallState> states = new TreeMap<>();
        final Map<Long, CallDirection> directions = new TreeMap<>();
    }

    static final class Snapshot {
        final int state;
        final int radioTech;

        Snapshot(int state, int radioTech) {
            this.state = state;
            this.radioTech = radioTech;
        }
    }

    static Map<Long, CallState> decodeCalls(ByteBuffer payload) throws IOException {
        return decodeCallSnapshot(payload).states;
    }

    static CallListSnapshot decodeCallSnapshot(ByteBuffer payload) throws IOException {
        List<ByteBuffer> calls = new ArrayList<>();
        readFields(payload, 0, 2, calls);
        CallListSnapshot snapshot = new CallListSnapshot();
        CallState[] validStates = CallState.values();
        for (ByteBuffer call : calls) {
            long[] fields = readFields(call, 5, -1, null, 5);
            long state = fields[1];
            long index = fields[2];
            if (state < 0 || state >= validStates.length || index < 0
                    || index > 0xffffffffL) {
                throw new IOException("Missing or invalid IMS call index or state");
            }
            if (snapshot.states.put(index, validStates[(int) state]) != null) {
                throw new IOException("Duplicate IMS call index");
            }
            long mobileTerminated = fields[5];
            CallDirection direction = CallDirection.UNKNOWN;
            if (mobileTerminated == 0) {
                direction = CallDirection.OUTGOING;
            } else if (mobileTerminated > 0) {
                direction = CallDirection.INCOMING;
            }
            snapshot.directions.put(index, direction);
        }
        return snapshot;
    }

    static Snapshot decodeRegistration(ByteBuffer payload) throws IOException {
        long[] fields = readFields(payload, 4);
        if (fields[1] < REGISTERED || fields[1] > REGISTERING) {
            throw new IOException("Missing or unknown IMS registration state");
        }
        int radioTech = fields[4] >= 0 && fields[4] <= Integer.MAX_VALUE
                ? (int) fields[4] : -1;
        return new Snapshot((int) fields[1], radioTech);
    }

    static long[] readFields(ByteBuffer buffer, int max) throws IOException {
        return readFields(buffer, max, -1, null);
    }

    static VoiceStatus decodeVoiceStatus(ByteBuffer payload, Snapshot registration)
            throws IOException {
        final int voiceCallType = 0;
        final int disabled = 0;
        final int enabled = 2;
        final int unsupported = 3;
        List<ByteBuffer> services = new ArrayList<>();
        readFields(payload, 0, 2, services);
        boolean disabledWithoutRat = false;
        boolean matchingEnabled = false;
        for (ByteBuffer service : services) {
            List<ByteBuffer> accessEntries = new ArrayList<>();
            long[] info = readFields(service, 4, 7, accessEntries);
            if (info[1] != 1 || info[3] != voiceCallType) {
                continue;
            }
            disabledWithoutRat |= info[4] == disabled || info[4] == unsupported;
            for (ByteBuffer entry : accessEntries) {
                List<ByteBuffer> reportedRegistration = new ArrayList<>();
                long[] access = readFields(entry, 3, 4, reportedRegistration);
                boolean unavailable = access[2] == disabled || access[2] == unsupported;
                if (access[1] < 0) {
                    disabledWithoutRat |= unavailable;
                    continue;
                }
                if (access[1] != registration.radioTech) {
                    continue;
                }
                if (unavailable || access[3] > 0) {
                    return VoiceStatus.DISABLED;
                }
                if (access[2] == enabled && registration.state == REGISTERED
                        && (access[1] == 14 || access[1] == 19)) {
                    boolean accessRegistered = true;
                    for (ByteBuffer reported : reportedRegistration) {
                        accessRegistered &= decodeRegistration(reported).state == REGISTERED;
                    }
                    matchingEnabled |= accessRegistered;
                }
            }
        }
        if (matchingEnabled) {
            return VoiceStatus.ENABLED;
        }
        return disabledWithoutRat ? VoiceStatus.DISABLED : VoiceStatus.UNKNOWN;
    }

    private static long[] readFields(ByteBuffer buffer, int max, int nestedField,
            List<ByteBuffer> nested) throws IOException {
        return readFields(buffer, max, nestedField, nested, -1);
    }

    private static long[] readFields(ByteBuffer buffer, int max, int nestedField,
            List<ByteBuffer> nested, int varintField) throws IOException {
        long[] values = new long[max + 1];
        java.util.Arrays.fill(values, -1);
        boolean sawTypedVarint = false;
        while (buffer.hasRemaining()) {
            long key = readVarint(buffer);
            long field = key >>> 3;
            if (field == 0 || field > 0x1fffffff) {
                throw new IOException("Invalid protobuf field");
            }
            int wire = (int) (key & 7);
            if (field == varintField) {
                if (wire != 0 || sawTypedVarint) {
                    throw new IOException("Invalid IMS call direction field");
                }
                sawTypedVarint = true;
            }
            long value = -1;
            if (wire == 0) {
                value = readVarint(buffer);
            } else if (wire == 5 && buffer.remaining() >= 4) {
                value = Integer.toUnsignedLong(buffer.getInt());
            } else if (wire == 2 || wire == 1) {
                long length = wire == 1 ? 8 : readVarint(buffer);
                if (length < 0 || length > buffer.remaining()) {
                    throw new IOException("Truncated protobuf field");
                }
                if (wire == 2 && field == nestedField) {
                    ByteBuffer message = buffer.slice().order(ByteOrder.LITTLE_ENDIAN);
                    message.limit((int) length);
                    nested.add(message);
                }
                buffer.position(buffer.position() + (int) length);
            } else {
                throw new IOException("Invalid or truncated protobuf field");
            }
            if (field <= max) {
                values[(int) field] = value;
            }
        }
        return values;
    }

    private static long readVarint(ByteBuffer buffer) throws IOException {
        long value = 0;
        for (int shift = 0; shift <= 63 && buffer.hasRemaining(); shift += 7) {
            int next = buffer.get() & 255;
            if (shift == 63 && next > 1) {
                break;
            }
            value |= (long) (next & 127) << shift;
            if (next < 128) {
                return value;
            }
        }
        throw new IOException("Invalid protobuf varint");
    }
}
