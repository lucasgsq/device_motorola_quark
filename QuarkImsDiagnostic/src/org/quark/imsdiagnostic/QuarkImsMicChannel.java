package org.quark.imsdiagnostic;

import android.content.Context;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioRecord;
import android.media.AudioRecordingConfiguration;
import android.media.AudioTimestamp;
import android.media.MediaRecorder;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.util.Log;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.util.Arrays;

/** Transient uplink PCM for one answered call, between the phone process and its registrar. */
final class QuarkImsMicChannel {
    private static final String NAME = "quark_ims_microphone_v1";
    private static final String TAG = "QuarkImsDiagnostic";
    private static final int PHONE_UID = 1001;

    static final class Source implements AutoCloseable {
        private final LocalServerSocket listener;
        private final long callId;
        private final int rate;
        private volatile LocalSocket peer;
        private volatile boolean closed;

        Source(long callId, int rate) throws IOException {
            if (android.os.Process.myUid() != 0 || callId <= 0 || (rate != 8000 && rate != 16000))
                throw new IOException("Invalid IMS microphone source");
            this.callId = callId;
            this.rate = rate;
            listener = new LocalServerSocket(NAME);
        }

        DataInputStream open() throws IOException {
            while (!closed) {
                LocalSocket socket = listener.accept();
                synchronized (this) {
                    if (closed) {
                        socket.close();
                        break;
                    }
                    peer = socket;
                }
                boolean accepted = false;
                try {
                    if (socket.getPeerCredentials().getUid() != PHONE_UID) continue;
                    socket.setSoTimeout(1500);
                    DataInputStream audio = new DataInputStream(socket.getInputStream());
                    if (audio.readLong() != callId) continue;
                    DataOutputStream reply = new DataOutputStream(socket.getOutputStream());
                    reply.writeInt(rate);
                    reply.flush();
                    accepted = true;
                    return audio;
                } catch (IOException disconnected) {
                    if (closed) break;
                } finally {
                    if (!accepted) socket.close();
                }
            }
            throw new IOException("IMS microphone closed");
        }

        @Override public synchronized void close() {
            closed = true;
            try {
                if (peer != null) peer.close();
            } catch (IOException ignored) {}
            try {
                listener.close();
            } catch (IOException ignored) {}
        }
    }

    static final class Capture implements AutoCloseable, Runnable {
        private final Context context;
        private final long callId;
        private volatile boolean closed;
        private LocalSocket socket;
        private AudioRecord mic;

        Capture(Context context, long callId) {
            this.context = context;
            this.callId = callId;
            new Thread(this, "quark-ims-phone-mic").start();
        }

        @Override public void run() {
            byte[] pcm = null;
            int captureRate = 0;
            int timestampSamples = 0;
            long peakQueuedFrames = 0;
            try (LocalSocket link = new LocalSocket()) {
                synchronized (this) {
                    if (closed || android.os.Process.myUid() != PHONE_UID) return;
                    socket = link;
                }
                link.connect(new LocalSocketAddress(NAME, LocalSocketAddress.Namespace.ABSTRACT));
                if (link.getPeerCredentials().getUid() != 0) return;
                link.setSoTimeout(1500);
                DataOutputStream output = new DataOutputStream(link.getOutputStream());
                output.writeLong(callId);
                output.flush();
                int rate = new DataInputStream(link.getInputStream()).readInt();
                if (rate != 8000 && rate != 16000) return;
                captureRate = rate;
                int channel = AudioFormat.CHANNEL_IN_MONO;
                int format = AudioFormat.ENCODING_PCM_16BIT;
                int min = AudioRecord.getMinBufferSize(rate, channel, format);
                if (min <= 0) return;
                pcm = new byte[rate / 25];
                synchronized (this) {
                    if (closed) return;
                    mic = new AudioRecord(MediaRecorder.AudioSource.VOICE_COMMUNICATION, rate, channel,
                            format, Math.max(min, 2 * pcm.length));
                    Log.i(TAG, "IMS_AUDIO_CAPTURE rate=" + rate
                            + " buffer_frames=" + mic.getBufferSizeInFrames());
                    AudioManager audio = context.getSystemService(AudioManager.class);
                    if (audio != null) {
                        for (AudioDeviceInfo input : audio.getDevices(AudioManager.GET_DEVICES_INPUTS)) {
                            if (input.getType() == AudioDeviceInfo.TYPE_WIRED_HEADSET) {
                                mic.setPreferredDevice(input);
                                break;
                            }
                        }
                    }
                    mic.startRecording();
                }
                int offset = 0;
                boolean first = true;
                long readFrames = 0;
                long nextSample = rate;
                AudioTimestamp timestamp = new AudioTimestamp();
                while (!closed) {
                    int size = mic.read(pcm, offset, pcm.length - offset, AudioRecord.READ_BLOCKING);
                    if (size <= 0) break;
                    offset += size;
                    readFrames += size / 2;
                    if (readFrames >= nextSample) {
                        if (mic.getTimestamp(timestamp, AudioTimestamp.TIMEBASE_MONOTONIC)
                                == AudioRecord.SUCCESS) {
                            ++timestampSamples;
                            peakQueuedFrames = Math.max(peakQueuedFrames,
                                    timestamp.framePosition - readFrames);
                        }
                        nextSample += rate;
                    }
                    if (offset != pcm.length) continue;
                    if (first) {
                        AudioRecordingConfiguration config = mic.getActiveRecordingConfiguration();
                        if (config != null)
                            Log.i(TAG, "IMS_PHONE_MIC_SILENCED=" + (config.isClientSilenced() ? 1 : 0));
                        first = false;
                    }
                    output.write(pcm);
                    offset = 0;
                }
            } catch (IOException | RuntimeException unavailable) {
                if (!closed) Log.i(TAG, "IMS_PHONE_MIC_UNAVAILABLE=1");
            } finally {
                if (timestampSamples > 0) {
                    Log.i(TAG, "IMS_AUDIO_CAPTURE_QUEUE peak_ms="
                            + (peakQueuedFrames * 1000 / captureRate)
                            + " samples=" + timestampSamples);
                }
                synchronized (this) {
                    if (mic != null) {
                        mic.release();
                        mic = null;
                    }
                    socket = null;
                }
                if (pcm != null) Arrays.fill(pcm, (byte) 0);
            }
        }

        @Override public synchronized void close() {
            closed = true;
            try {
                if (socket != null) socket.close();
            } catch (IOException ignored) {}
            if (mic != null) {
                try {
                    if (mic.getRecordingState() == AudioRecord.RECORDSTATE_RECORDING) mic.stop();
                } catch (IllegalStateException ignored) {}
            }
        }
    }
}
