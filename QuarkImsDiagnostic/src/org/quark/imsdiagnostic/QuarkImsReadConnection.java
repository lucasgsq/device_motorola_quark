package org.quark.imsdiagnostic;

import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;

import java.io.Closeable;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.function.IntConsumer;

final class QuarkImsReadConnection implements Closeable {
    private static final String SOCKET = "/dev/socket/qmux_radio/rild_ims0";
    private final LocalSocket socket;
    private final DataInputStream input;
    private final DataOutputStream output;
    private final QuarkImsFrameTransport transport;
    private final StructPollfd[] poll;

    QuarkImsReadConnection(IntConsumer onEvent) throws IOException {
        socket = new LocalSocket();
        try {
            socket.connect(new LocalSocketAddress(SOCKET, LocalSocketAddress.Namespace.FILESYSTEM));
            socket.setSoTimeout(2000);
            input = new DataInputStream(socket.getInputStream());
            output = new DataOutputStream(socket.getOutputStream());
            transport = new QuarkImsFrameTransport(onEvent);
            StructPollfd fd = new StructPollfd();
            fd.fd = socket.getFileDescriptor();
            fd.events = (short) OsConstants.POLLIN;
            poll = new StructPollfd[]{fd};
        } catch (IOException e) {
            try {
                socket.close();
            } catch (IOException closeError) {
                e.addSuppressed(closeError);
            }
            throw e;
        }
    }

    void readEvents() throws IOException {
        try {
            for (int frame = 0; frame < 8 && Os.poll(poll, 0) > 0; frame++) {
                if ((poll[0].revents & OsConstants.POLLIN) == 0) {
                    throw new IOException("IMS socket disconnected");
                }
                transport.readFrame(input);
            }
        } catch (ErrnoException e) {
            throw e.rethrowAsIOException();
        }
    }

    QuarkImsRegistration.Snapshot queryRegistration() throws IOException {
        return QuarkImsRegistration.decodeRegistration(query(1));
    }

    QuarkImsRegistration.VoiceStatus queryVoice(QuarkImsRegistration.Snapshot registration)
            throws IOException {
        return QuarkImsRegistration.decodeVoiceStatus(query(29), registration);
    }

    QuarkImsRegistration.CallListSnapshot queryCalls() throws IOException {
        return QuarkImsRegistration.decodeCallSnapshot(query(6));
    }

    private ByteBuffer query(int id) throws IOException {
        return ByteBuffer.wrap(transport.query(input, output, id)).order(ByteOrder.LITTLE_ENDIAN);
    }

    @Override public void close() throws IOException {
        socket.close();
    }

    void requestRegistration() throws IOException {
        transport.requestRegistration(input, output);
    }
}
