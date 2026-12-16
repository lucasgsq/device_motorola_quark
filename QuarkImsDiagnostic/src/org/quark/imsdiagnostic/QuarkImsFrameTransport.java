package org.quark.imsdiagnostic;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.Executor;
import java.util.function.Consumer;
import java.util.function.IntConsumer;

final class QuarkImsFrameTransport {
    private static final int MAX_FRAME = 65535;
    private static final int MAX_PENDING = 16;
    private final Map<Integer, Pending> pending = new HashMap<>();
    private final IntConsumer onEvent;
    private int nextToken = 1;

    interface Reply {
        void complete(long error, byte[] payload);
    }

    private static final class Pending {
        final int request;
        final Reply reply;

        Pending(int request, Reply reply) {
            this.request = request;
            this.reply = reply;
        }
    }

    QuarkImsFrameTransport(IntConsumer onEvent) {
        this.onEvent = onEvent;
    }

    byte[] query(DataInputStream input, DataOutputStream output, int request) throws IOException {
        return exchange(input, output, request, new byte[0]);
    }

    QuarkImsCallFeature.Transport callTransport(DataInputStream input, DataOutputStream output,
            Executor worker, Consumer<IOException> onFailure) {
        return new QuarkImsCallFeature.Transport() {
            private boolean usable = true;

            @Override public void send(int request, byte[] payload, Consumer<Boolean> reply) {
                worker.execute(() -> {
                    if (!usable || (request != 2 && request != 3 && request != 4)) {
                        reply.accept(false);
                        return;
                    }
                    boolean accepted = false;
                    try {
                        exchange(input, output, request, payload);
                        accepted = true;
                    } catch (RejectedRequest e) {
                        // A modem error completes this request without corrupting the stream.
                    } catch (IOException e) {
                        usable = false;
                        onFailure.accept(e);
                    }
                    reply.accept(accepted);
                });
            }
        };
    }

    private byte[] exchange(DataInputStream input, DataOutputStream output, int request,
            byte[] payload) throws IOException {
        byte[][] result = new byte[1][];
        long[] error = {-1};
        int token = send(output, request, payload, (code, response) -> {
            error[0] = code;
            result[0] = response;
        });
        try {
            for (int frame = 0; frame < 8 && result[0] == null; frame++) {
                readFrame(input);
            }
            if (result[0] == null) {
                throw new IOException("Matching IMS response not received");
            }
            if (error[0] != 0) {
                throw new RejectedRequest(error[0]);
            }
            return result[0];
        } finally {
            pending.remove(token);
        }
    }

    private static final class RejectedRequest extends IOException {
        RejectedRequest(long error) {
            super("IMS response error " + error);
        }
    }

    int send(DataOutputStream output, int request, byte[] payload, Reply reply) throws IOException {
        if (pending.size() >= MAX_PENDING || nextToken <= 0) {
            throw new IOException("IMS request limit reached");
        }
        int token = nextToken++;
        pending.put(token, new Pending(request, reply));
        try {
            writeFrame(output, token, 1, request, 0, payload);
        } catch (IOException e) {
            pending.remove(token);
            throw e;
        }
        return token;
    }

    void expire(int token) {
        Pending request = pending.remove(token);
        if (request != null) {
            request.reply.complete(-1, new byte[0]);
        }
    }

    void readFrame(DataInputStream input) throws IOException {
        int length = input.readInt();
        if (length < 2 || length > MAX_FRAME) {
            throw new IOException("Invalid IMS frame length");
        }
        byte[] frame = new byte[length];
        input.readFully(frame);
        int tagLength = frame[0] & 255;
        if (tagLength == 0 || tagLength >= length) {
            throw new IOException("Invalid IMS tag length");
        }
        long[] tag = QuarkImsRegistration.readFields(
                ByteBuffer.wrap(frame, 1, tagLength).order(ByteOrder.LITTLE_ENDIAN), 4);
        long rawToken = tag[1];
        long request = tag[3];
        if (rawToken < 0 || request <= 0 || request > Integer.MAX_VALUE || tag[4] < 0) {
            throw new IOException("Missing or invalid IMS tag fields");
        }
        if (tag[2] == 3) {
            onEvent.accept((int) request);
            return;
        }
        Pending operation = rawToken <= Integer.MAX_VALUE ? pending.get((int) rawToken) : null;
        if (tag[2] == 2 && operation != null && request == operation.request) {
            pending.remove((int) rawToken);
            byte[] payload = java.util.Arrays.copyOfRange(frame, tagLength + 1, frame.length);
            operation.reply.complete(tag[4], payload);
        }
    }

    static void writeFrame(DataOutputStream output, int token, int type, int request,
            int error, byte[] payload) throws IOException {
        if (request <= 0 || error < 0) {
            throw new IOException("Invalid IMS frame tag");
        }
        ByteArrayOutputStream tagBytes = new ByteArrayOutputStream();
        DataOutputStream tag = new DataOutputStream(tagBytes);
        tag.writeByte(13);
        tag.writeInt(Integer.reverseBytes(token));
        tag.writeByte(16);
        writeVarint(tag, type);
        tag.writeByte(24);
        writeVarint(tag, request);
        tag.writeByte(32);
        writeVarint(tag, error);
        if (payload.length > MAX_FRAME - 1 - tagBytes.size()) {
            throw new IOException("IMS frame too large");
        }
        output.writeInt(1 + tagBytes.size() + payload.length);
        output.writeByte(tagBytes.size());
        tagBytes.writeTo(output);
        output.write(payload);
        output.flush();
    }

    private static void writeVarint(DataOutputStream output, int value) throws IOException {
        while ((value & ~127) != 0) {
            output.writeByte((value & 127) | 128);
            value >>>= 7;
        }
        output.writeByte(value);
    }

    void requestRegistration(DataInputStream input, DataOutputStream output)
            throws IOException {
        exchange(input, output, 26, new byte[]{8, 1});
    }
}
