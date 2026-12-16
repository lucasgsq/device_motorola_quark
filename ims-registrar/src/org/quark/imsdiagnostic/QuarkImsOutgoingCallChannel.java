package org.quark.imsdiagnostic;

import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;

/** Local IPC for a call owned by an already registered IMS session. */
public final class QuarkImsOutgoingCallChannel implements AutoCloseable {
    private static final String SOCKET = "quark_ims_outgoing_v1";
    private static final int PHONE_UID = 1001;
    private static final int MAGIC = 0x51494331;
    private static final int READ = 0, START = 1, END = 2, ACCEPT = 3, CALLER_ID = 4;

    public enum State { IDLE, DIALING, RINGING, ACTIVE, ENDED, FAILED, INCOMING }

    public static final class Snapshot {
        public final boolean signalingReady;
        public final boolean mediaReady;
        public final long callId;
        public final State state;

        public Snapshot(boolean signalingReady, boolean mediaReady, long callId, State state) {
            if (state == null || (state == State.IDLE ? callId != 0 : callId <= 0))
                throw new IllegalArgumentException("Invalid IMS call snapshot");
            this.signalingReady = signalingReady;
            this.mediaReady = mediaReady;
            this.callId = callId;
            this.state = state;
        }

        public boolean ready() {
            return signalingReady && mediaReady;
        }
    }

    /** Methods return promptly. The registrar owns the SIP and media threads. */
    public interface Backend {
        Snapshot snapshot();
        long start(String e164);
        boolean end(long callId);
        default boolean accept(long callId) { return false; }
        default String callerId(long callId) { return null; }
    }

    private final LocalServerSocket listener;
    private final Backend backend;
    private volatile boolean closed;

    private QuarkImsOutgoingCallChannel(LocalServerSocket listener, Backend backend) {
        this.listener = listener;
        this.backend = backend;
        Thread worker = new Thread(new Runnable() {
            @Override public void run() { serve(); }
        }, "quark-ims-outgoing");
        worker.setDaemon(true);
        worker.start();
    }

    public static QuarkImsOutgoingCallChannel open(Backend backend) throws IOException {
        if (android.os.Process.myUid() != 0) throw new IOException("IMS transport requires trusted UID");
        return new QuarkImsOutgoingCallChannel(new LocalServerSocket(SOCKET), backend);
    }

    private void serve() {
        while (!closed) {
            LocalSocket connection;
            try {
                connection = listener.accept();
            } catch (IOException stopping) {
                return;
            }
            try (LocalSocket socket = connection) {
                int peer = socket.getPeerCredentials().getUid();
                if (peer != PHONE_UID && peer != 0) continue;
                socket.setSoTimeout(400);
                DataInputStream input = new DataInputStream(socket.getInputStream());
                if (input.readInt() != MAGIC) continue;
                int request = input.readUnsignedByte();
                DataOutputStream output = new DataOutputStream(socket.getOutputStream());
                output.writeInt(MAGIC);
                switch (request) {
                    case READ:
                        Snapshot current = backend.snapshot();
                        output.writeBoolean(current.signalingReady);
                        output.writeBoolean(current.mediaReady);
                        output.writeLong(current.callId);
                        output.writeByte(current.state.ordinal());
                        break;
                    case START:
                        String destination = input.readUTF();
                        Snapshot snapshot = backend.snapshot();
                        if (validDestination(destination) && snapshot.ready()
                                && (snapshot.state == State.IDLE || snapshot.state == State.ENDED
                                || snapshot.state == State.FAILED))
                            output.writeLong(Math.max(0, backend.start(destination)));
                        else output.writeLong(0);
                        break;
                    case END:
                        long requested = input.readLong();
                        output.writeBoolean(requested > 0 && backend.end(requested));
                        break;
                    case ACCEPT:
                        long incoming = input.readLong();
                        output.writeBoolean(incoming > 0 && backend.accept(incoming));
                        break;
                    case CALLER_ID:
                        long ringing = input.readLong();
                        String caller = ringing > 0 ? backend.callerId(ringing) : null;
                        output.writeUTF(validDestination(caller) ? caller : "");
                        break;
                    default:
                        continue;
                }
                output.flush();
            } catch (IOException | IllegalArgumentException unavailable) {
                // Transient client failure must not terminate the registrar.
            }
        }
    }

    public static boolean validDestination(String destination) {
        return destination != null && destination.matches("\\+[1-9][0-9]{7,14}");
    }

    public static Snapshot read() throws IOException {
        try (LocalSocket socket = connect()) {
            DataInputStream response = request(socket, READ, null, 0);
            boolean signaling = response.readBoolean();
            boolean media = response.readBoolean();
            long id = response.readLong();
            int phase = response.readUnsignedByte();
            if (phase >= State.values().length) throw new IOException("Invalid IMS call state");
            try {
                return new Snapshot(signaling, media, id, State.values()[phase]);
            } catch (IllegalArgumentException badSnapshot) {
                throw new IOException("Invalid IMS call snapshot", badSnapshot);
            }
        }
    }

    public static long dial(String destination) throws IOException {
        if (!validDestination(destination)) return 0;
        try (LocalSocket socket = connect()) {
            long id = request(socket, START, destination, 0).readLong();
            return Math.max(0, id);
        }
    }

    public static boolean hangup(long id) throws IOException {
        if (id <= 0) return false;
        try (LocalSocket socket = connect()) {
            return request(socket, END, null, id).readBoolean();
        }
    }

    public static boolean answer(long id) throws IOException {
        if (id <= 0) return false;
        try (LocalSocket socket = connect()) {
            return request(socket, ACCEPT, null, id).readBoolean();
        }
    }

    static String readCallerId(long id) throws IOException {
        if (id <= 0) return null;
        try (LocalSocket socket = connect()) {
            String caller = request(socket, CALLER_ID, null, id).readUTF();
            return validDestination(caller) ? caller : null;
        }
    }

    private static LocalSocket connect() throws IOException {
        LocalSocket caller = new LocalSocket();
        try {
            caller.connect(new LocalSocketAddress(SOCKET, LocalSocketAddress.Namespace.ABSTRACT));
            caller.setSoTimeout(600);
            if (caller.getPeerCredentials().getUid() != 0)
                throw new IOException("Untrusted IMS call backend");
            return caller;
        } catch (IOException failure) {
            caller.close();
            throw failure;
        }
    }

    private static DataInputStream request(LocalSocket socket, int type, String destination, long id)
            throws IOException {
        DataOutputStream output = new DataOutputStream(socket.getOutputStream());
        output.writeInt(MAGIC);
        output.writeByte(type);
        if (type == START) output.writeUTF(destination);
        if (type == END || type == ACCEPT || type == CALLER_ID) output.writeLong(id);
        output.flush();
        DataInputStream input = new DataInputStream(socket.getInputStream());
        if (input.readInt() != MAGIC) throw new IOException("Unexpected IMS call reply");
        return input;
    }

    @Override public void close() throws IOException {
        closed = true;
        listener.close();
    }
}
