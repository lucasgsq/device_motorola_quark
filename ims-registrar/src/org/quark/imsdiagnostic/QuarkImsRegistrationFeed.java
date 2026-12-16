package org.quark.imsdiagnostic;

import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.SystemClock;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;

/** Transfers a verified SIP lease to the phone process without transferring SIP or SIM data. */
public final class QuarkImsRegistrationFeed implements AutoCloseable {
    private static final String SOCKET = "quark_ims_registration_v1";
    private static final int PHONE_UID = 1001;
    private static final int MAGIC = 0x51494d31;
    private static final long MAX_LEASE_MS = 86_400_000;
    public static final int OFFLINE = 0;
    public static final int REGISTERING = 1;
    public static final int REGISTERED = 2;

    private final LocalServerSocket listener;
    private final int radioTech;
    private final Thread worker;
    private volatile boolean closed;
    private volatile Snapshot current = new Snapshot(OFFLINE, 0);

    private QuarkImsRegistrationFeed(LocalServerSocket listener, int radioTech) {
        this.radioTech = radioTech;
        this.listener = listener;
        worker = new Thread(new Runnable() {
            @Override public void run() { serve(); }
        }, "quark-ims-registration-feed");
        worker.setDaemon(true);
        worker.start();
    }

    public static QuarkImsRegistrationFeed open() throws IOException { return open(14); }

    public static QuarkImsRegistrationFeed open(int radioTech) throws IOException {
        if (radioTech != 14 && radioTech != 19) throw new IOException("Unsupported IMS radio technology");
        if (android.os.Process.myUid() != 0) throw new IOException("IMS registrar requires trusted UID");
        return new QuarkImsRegistrationFeed(new LocalServerSocket(SOCKET), radioTech);
    }

    public void registering() {
        current = new Snapshot(REGISTERING, 0);
    }

    public void updateVerifiedLease(long expiresAt) {
        long remaining = expiresAt - SystemClock.elapsedRealtime();
        if (closed || remaining <= 0 || remaining > MAX_LEASE_MS)
            throw new IllegalArgumentException("Invalid IMS registration lease");
        current = new Snapshot(REGISTERED, expiresAt);
    }

    private void serve() {
        while (!closed) {
            LocalSocket connection;
            try {
                connection = listener.accept();
            } catch (IOException done) {
                return;
            }
            try (LocalSocket socket = connection) {
                int uid = socket.getPeerCredentials().getUid();
                if (uid != PHONE_UID && uid != 0) continue;
                DataOutputStream reply = new DataOutputStream(socket.getOutputStream());
                Snapshot snapshot = current;
                int phase = snapshot.phase();
                reply.writeInt(MAGIC);
                reply.writeInt(phase);
                reply.writeLong(phase == REGISTERED ? snapshot.expiresAt : 0);
                reply.writeInt(radioTech);
                reply.flush();
            } catch (IOException peerClosed) {
                // The next reader gets a fresh snapshot.
            }
        }
    }

    public static Snapshot read() throws IOException {
        try (LocalSocket socket = new LocalSocket()) {
            socket.connect(new LocalSocketAddress(SOCKET, LocalSocketAddress.Namespace.ABSTRACT));
            socket.setSoTimeout(350);
            if (socket.getPeerCredentials().getUid() != 0)
                throw new IOException("Untrusted IMS registrar");
            DataInputStream response = new DataInputStream(socket.getInputStream());
            int magic = response.readInt();
            int phase = response.readInt();
            long expiry = response.readLong();
            long remaining = expiry - SystemClock.elapsedRealtime();
            if (magic != MAGIC || phase < OFFLINE || phase > REGISTERED
                    || (phase == REGISTERED ? remaining > MAX_LEASE_MS : expiry != 0))
                throw new IOException("Invalid IMS registrar response");
            int technology;
            try { technology = response.readInt(); }
            catch (java.io.EOFException olderRegistrar) { technology = 14; }
            if (technology != 14 && technology != 19) throw new IOException("Invalid IMS radio technology");
            return new Snapshot(phase, expiry, technology);
        }
    }

    @Override public void close() throws IOException {
        closed = true;
        current = new Snapshot(OFFLINE, 0);
        listener.close();
    }

    public static final class Snapshot {
        private final int status;
        private final long expiresAt;
        private final int technology;

        public int radioTechnology() { return technology; }

        private Snapshot(int status, long expiresAt) { this(status, expiresAt, 14); }

        private Snapshot(int status, long expiresAt, int technology) {
            this.technology = technology;
            this.status = status;
            this.expiresAt = expiresAt;
        }

        public int phase() {
            return status == REGISTERED && expiresAt <= SystemClock.elapsedRealtime() ? OFFLINE : status;
        }
    }
}
