package org.quark.imsdiagnostic;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.media.MediaCodec;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.net.Network;
import android.os.SystemClock;
import android.util.Log;

import java.io.DataInputStream;
import java.io.IOException;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.nio.ByteBuffer;
import java.security.SecureRandom;
import java.util.Arrays;

/** Microphone and playback for one explicitly accepted, octet-aligned AMR stream. */
public final class QuarkImsAmrAudio implements QuarkImsSipDialog.Media {
    private static final int PCM = AudioFormat.ENCODING_PCM_16BIT;
    private static final String TIMING_TAG = "QuarkImsMedia";
    private final Network bearer;
    private final InetAddress local;
    private final SecureRandom random = new SecureRandom();
    private volatile boolean running;
    private volatile boolean txObserved;
    private volatile boolean rxObserved;
    private volatile int captureFrames;
    private volatile int captureSignalFrames;
    private DatagramSocket socket;
    private QuarkImsAmrSdp incomingMedia;
    private QuarkImsMicChannel.Source microphone;
    private long callId;
    private AudioTrack playback;
    private Thread uplink;
    private Thread downlink;

    public QuarkImsAmrAudio(Network bearer, InetAddress local) {
        this.bearer = bearer;
        this.local = local;
    }

    @Override public boolean ready() {
        MediaCodecList codecs = new MediaCodecList(MediaCodecList.REGULAR_CODECS);
        for (boolean wideband : new boolean[]{false, true}) {
            MediaFormat format = format(wideband, false);
            if (codecs.findDecoderForFormat(format) == null) return false;
            if (codecs.findEncoderForFormat(format(wideband, true)) == null) return false;
        }
        return true;
    }

    @Override public synchronized String prepareOffer() throws IOException {
        return prepare(null);
    }

    @Override public boolean canAnswer() { return true; }

    @Override public synchronized String prepareAnswer(String remoteOffer) throws IOException {
        return prepare(QuarkImsAmrSdp.incomingOffer(remoteOffer));
    }

    @Override public synchronized boolean startIncoming() throws IOException {
        return incomingMedia != null && startMedia(incomingMedia);
    }

    private String prepare(QuarkImsAmrSdp incoming) throws IOException {
        if (socket != null) throw new IOException("IMS audio offer already prepared");
        if (!ready()) throw new IOException("IMS audio is unavailable");
        if (incoming != null && local.getClass() != incoming.peer.getClass())
            throw new IOException("Unsupported IMS media address family");
        DatagramSocket prepared = new DatagramSocket(null);
        try {
            if (bearer != null) bearer.bindSocket(prepared);
            prepared.bind(new InetSocketAddress(local, 0));
            socket = prepared;
            txObserved = false;
            rxObserved = false;
            captureFrames = 0;
            captureSignalFrames = 0;
            long id = random.nextInt() & 0x7fffffff;
            incomingMedia = incoming;
            return incoming == null ? QuarkImsAmrSdp.offer(local, prepared.getLocalPort(), id)
                    : incoming.answerToOffer(local, prepared.getLocalPort(), id);
        } catch (IOException | RuntimeException failure) {
            prepared.close();
            socket = null;
            throw failure;
        }
    }

    @Override public synchronized boolean start(String answer) throws IOException {
        if (incomingMedia != null) return false;
        return startMedia(QuarkImsAmrSdp.answer(answer));
    }

    @Override public synchronized void setCallId(long id) {
        callId = id;
    }

    private boolean startMedia(QuarkImsAmrSdp remote) throws IOException {
        if (running || socket == null || !ready() || local.getClass() != remote.peer.getClass()) return false;
        final int rate = remote.wideband ? 16000 : 8000;
        int minimumOut = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_MONO, PCM);
        if (minimumOut <= 0 || callId <= 0) return false;
        MediaCodec encoder = null, decoder = null;
        try {
            socket.connect(remote.peer, remote.port);
            if (incomingMedia == null) discardEarlyMedia(socket);
            socket.setSoTimeout(250);
            microphone = new QuarkImsMicChannel.Source(callId, rate);
            playback = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                            .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build())
                    .setAudioFormat(new AudioFormat.Builder().setEncoding(PCM)
                            .setSampleRate(rate).setChannelMask(AudioFormat.CHANNEL_OUT_MONO).build())
                    .setTransferMode(AudioTrack.MODE_STREAM)
                    .setBufferSizeInBytes(Math.max(minimumOut, 2 * (rate / 25))).build();
            if (playback.getState() != AudioTrack.STATE_INITIALIZED)
                throw new IOException("Could not initialize IMS audio devices");
            System.out.println("IMS_AUDIO_PLAYBACK rate=" + rate
                    + " buffer_frames=" + playback.getBufferSizeInFrames());

            encoder = codec(remote.wideband, true, remote.bitRate);
            decoder = codec(remote.wideband, false, remote.bitRate);
            final MediaCodec txCodec = encoder;
            final MediaCodec rxCodec = decoder;
            final DatagramSocket mediaSocket = socket;
            final QuarkImsMicChannel.Source source = microphone;
            final AudioTrack speaker = playback;
            final QuarkImsAmrRtp rtp = new QuarkImsAmrRtp(remote.wideband, remote.payload,
                    random.nextInt(), random.nextInt(65536), random.nextInt());
            playback.play();
            running = true;
            uplink = new Thread(new Runnable() {
                @Override public void run() {
                    try { transmit(rate, rtp, txCodec, source, mediaSocket); }
                    finally { txCodec.release(); }
                }
            }, "quark-ims-amr-tx");
            downlink = new Thread(new Runnable() {
                @Override public void run() {
                    try { receive(rtp, rxCodec, speaker, mediaSocket); }
                    finally { rxCodec.release(); }
                }
            }, "quark-ims-amr-rx");
            uplink.start();
            downlink.start();
            return true;
        } catch (IOException | RuntimeException failure) {
            if (encoder != null && (uplink == null || !uplink.isAlive())) encoder.release();
            if (decoder != null && (downlink == null || !downlink.isAlive())) decoder.release();
            stop();
            if (failure instanceof IOException) throw (IOException) failure;
            throw new IOException("Unable to start negotiated IMS audio", failure);
        }
    }

    private static void discardEarlyMedia(DatagramSocket transport) throws IOException {
        byte[] scratch = new byte[1200];
        DatagramPacket packet = new DatagramPacket(scratch, scratch.length);
        long deadline = SystemClock.elapsedRealtime() + 60;
        int discarded = 0;
        transport.setSoTimeout(1);
        try {
            while (discarded < 1024 && SystemClock.elapsedRealtime() < deadline) {
                packet.setLength(scratch.length);
                transport.receive(packet);
                ++discarded;
            }
        } catch (java.net.SocketTimeoutException empty) {
            // The final media worker takes over when the pre-answer queue is empty.
        } finally {
            Arrays.fill(scratch, (byte) 0);
        }
        Log.i(TIMING_TAG, "IMS_AUDIO_EARLY_RTP_DISCARDED=" + discarded);
    }

    private void transmit(int rate, QuarkImsAmrRtp rtp, MediaCodec encoder, QuarkImsMicChannel.Source source,
            DatagramSocket transport) {
        byte[] pcm = new byte[rate / 25]; // One 20 ms mono PCM16 frame.
        boolean first = true;
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        long started = elapsedUs();
        long firstOutputUs = -1;
        long peakEncodeUs = 0;
        int submitted = 0;
        int sent = 0;
        try {
            DataInputStream input = source.open();
            while (running) {
                input.readFully(pcm);
                ++captureFrames;
                for (int i = 0; i < pcm.length; i += 2) {
                    int sample = (short) ((pcm[i] & 255) | (pcm[i + 1] << 8));
                    if (Math.abs(sample) >= 256) {
                        ++captureSignalFrames;
                        break;
                    }
                }
                if (queue(encoder, pcm, elapsedUs())) ++submitted;
                byte[] frame;
                while ((frame = take(encoder, info, 0)) != null) {
                    byte[] packet = rtp.packetize(frame, first);
                    transport.send(new DatagramPacket(packet, packet.length));
                    long now = elapsedUs();
                    if (firstOutputUs < 0) firstOutputUs = now - started;
                    peakEncodeUs = Math.max(peakEncodeUs, now - info.presentationTimeUs);
                    ++sent;
                    first = false;
                    txObserved = true;
                }
            }
        } catch (IOException | RuntimeException failure) {
            if (running) System.out.println("IMS_PHONE_MIC_STREAM_LOST=1");
        } finally {
            Log.i(TIMING_TAG, "IMS_AUDIO_TX_TIMING first_rtp_ms=" + millis(firstOutputUs)
                    + " peak_codec_ms=" + millis(peakEncodeUs) + " captured=" + captureFrames
                    + " submitted=" + submitted + " sent=" + sent);
            Arrays.fill(pcm, (byte) 0);
            source.close();
        }
    }

    private void receive(QuarkImsAmrRtp rtp, MediaCodec decoder, AudioTrack speaker,
            DatagramSocket transport) {
        byte[] wire = new byte[1200];
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        long started = elapsedUs();
        long firstInputUs = -1;
        long firstOutputUs = -1;
        long peakDecodeUs = 0;
        int received = 0;
        int submitted = 0;
        int playedPackets = 0;
        long writtenFrames = 0;
        long peakQueuedFrames = 0;
        try {
            while (running) {
                DatagramPacket packet = new DatagramPacket(wire, wire.length);
                try { transport.receive(packet); }
                catch (java.net.SocketTimeoutException idle) { continue; }
                byte[] frame;
                try { frame = rtp.extract(Arrays.copyOf(wire, packet.getLength())); }
                catch (IllegalArgumentException unsupported) { continue; }
                long arrival = elapsedUs();
                if (firstInputUs < 0) firstInputUs = arrival - started;
                ++received;
                if (queue(decoder, frame, arrival)) ++submitted;
                byte[] pcm;
                while ((pcm = take(decoder, info, 1000)) != null) {
                    peakDecodeUs = Math.max(peakDecodeUs, elapsedUs() - info.presentationTimeUs);
                    int written = speaker.write(pcm, 0, pcm.length, AudioTrack.WRITE_BLOCKING);
                    if (written > 0 && running
                            && speaker.getPlayState() == AudioTrack.PLAYSTATE_PLAYING) {
                        if (firstOutputUs < 0) firstOutputUs = elapsedUs() - started;
                        ++playedPackets;
                        rxObserved = true;
                        writtenFrames += written / 2;
                        long played = Integer.toUnsignedLong(speaker.getPlaybackHeadPosition());
                        peakQueuedFrames = Math.max(peakQueuedFrames, writtenFrames - played);
                    }
                }
            }
        } catch (IOException | RuntimeException failure) {
            // No packet payload or media data is logged.
        } finally {
            Log.i(TIMING_TAG, "IMS_AUDIO_RX_TIMING first_rtp_ms=" + millis(firstInputUs)
                    + " first_pcm_ms=" + millis(firstOutputUs)
                    + " peak_codec_ms=" + millis(peakDecodeUs) + " received=" + received
                    + " submitted=" + submitted + " played=" + playedPackets);
            if (writtenFrames > 0) {
                System.out.println("IMS_AUDIO_PLAYBACK_QUEUE peak_ms="
                        + (peakQueuedFrames * 1000 / speaker.getSampleRate())
                        + " underruns=" + speaker.getUnderrunCount());
            }
            mediaWorkerExited(transport);
        }
    }

    private void mediaWorkerExited(DatagramSocket transport) {
        running = false;
        transport.close();
    }

    private static long elapsedUs() {
        return SystemClock.elapsedRealtimeNanos() / 1000;
    }

    private static long millis(long micros) {
        return micros < 0 ? -1 : micros / 1000;
    }

    private static boolean queue(MediaCodec codec, byte[] data, long presentation) throws IOException {
        int index = codec.dequeueInputBuffer(10000);
        if (index < 0) return false;
        ByteBuffer input = codec.getInputBuffer(index);
        if (input == null || input.capacity() < data.length) throw new IOException("Invalid AMR codec input");
        input.clear();
        input.put(data);
        codec.queueInputBuffer(index, 0, data.length, presentation, 0);
        return true;
    }

    private static byte[] take(MediaCodec codec, MediaCodec.BufferInfo info, long timeout) throws IOException {
        int index = codec.dequeueOutputBuffer(info, timeout);
        if (index < 0) return null;
        try {
            if (info.size <= 0 || (info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) return null;
            ByteBuffer output = codec.getOutputBuffer(index);
            if (output == null || info.size > 1024) throw new IOException("Invalid AMR codec output");
            byte[] frame = new byte[info.size];
            output.position(info.offset);
            output.get(frame);
            return frame;
        } finally {
            codec.releaseOutputBuffer(index, false);
        }
    }

    private static MediaFormat format(boolean wideband, boolean encoder) {
        MediaFormat format = MediaFormat.createAudioFormat(wideband ? "audio/amr-wb" : "audio/3gpp",
                wideband ? 16000 : 8000, 1);
        if (encoder) format.setInteger(MediaFormat.KEY_BIT_RATE, wideband ? 12650 : 12200);
        return format;
    }

    private static MediaCodec codec(boolean wideband, boolean encoder, int bitRate) throws IOException {
        MediaFormat format = format(wideband, encoder);
        if (encoder) format.setInteger(MediaFormat.KEY_BIT_RATE, bitRate);
        String mime = format.getString(MediaFormat.KEY_MIME);
        MediaCodec codec = encoder ? MediaCodec.createEncoderByType(mime) : MediaCodec.createDecoderByType(mime);
        try {
            codec.configure(format, null, null, encoder ? MediaCodec.CONFIGURE_FLAG_ENCODE : 0);
            codec.start();
            return codec;
        } catch (RuntimeException failure) {
            codec.release();
            throw failure;
        }
    }

    public void reportCapture() {
        System.out.println("IMS_MIC_CAPTURE_FRAMES=" + captureFrames
                + " ABOVE_THRESHOLD=" + captureSignalFrames);
    }

    public boolean transmitted() { return txObserved; }

    public boolean playedReceived() { return rxObserved; }

    @Override public synchronized void stop() {
        incomingMedia = null;
        running = false;
        if (socket != null) socket.close();
        if (microphone != null) microphone.close();
        if (playback != null && playback.getPlayState() == AudioTrack.PLAYSTATE_PLAYING) playback.stop();
        waitFor(uplink);
        waitFor(downlink);
        if (playback != null) playback.release();
        socket = null;
        microphone = null;
        callId = 0;
        playback = null;
        uplink = null;
        downlink = null;
    }

    private static void waitFor(Thread worker) {
        if (worker == null) return;
        try { worker.join(400); }
        catch (InterruptedException interrupted) { Thread.currentThread().interrupt(); }
    }
}
