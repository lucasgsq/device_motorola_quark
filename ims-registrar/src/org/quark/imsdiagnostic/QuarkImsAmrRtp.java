package org.quark.imsdiagnostic;

import java.nio.ByteBuffer;
import java.util.Arrays;

/** Single-frame, octet-aligned AMR RTP for a negotiated audio stream. */
public final class QuarkImsAmrRtp {
    private static final int RTP_HEADER = 12;
    private static final int[] NB_BITS = {95, 103, 118, 134, 148, 159, 204, 244, 39};
    private static final int[] WB_BITS = {132, 177, 253, 285, 317, 365, 397, 461, 477, 40};
    private final boolean wideband;
    private final int payloadType;
    private final int ssrc;
    private int sequence;
    private int timestamp;

    public QuarkImsAmrRtp(boolean wideband, int payloadType, int ssrc, int initialSequence,
            int initialTimestamp) {
        if (payloadType < 96 || payloadType > 127 || (initialSequence & ~0xffff) != 0)
            throw new IllegalArgumentException("Invalid AMR RTP parameters");
        this.wideband = wideband;
        this.payloadType = payloadType;
        this.ssrc = ssrc;
        sequence = initialSequence;
        timestamp = initialTimestamp;
    }

    public byte[] packetize(byte[] codecFrame, boolean firstSpeechFrame) {
        if (codecFrame.length == 0 || (codecFrame[0] & 0x83) != 0)
            throw new IllegalArgumentException("Invalid AMR storage header");
        int bytes = frameBytes((codecFrame[0] >> 3) & 15);
        if (bytes < 0 || codecFrame.length != 1 + bytes)
            throw new IllegalArgumentException("Invalid AMR frame length");
        ByteBuffer packet = ByteBuffer.allocate(RTP_HEADER + 1 + codecFrame.length);
        packet.put((byte) 0x80).put((byte) (payloadType | (firstSpeechFrame ? 0x80 : 0)));
        packet.putShort((short) sequence).putInt(timestamp).putInt(ssrc);
        packet.put((byte) 0xf0).put(codecFrame); // No codec mode request, one table-of-contents entry.
        sequence = (sequence + 1) & 0xffff;
        timestamp += wideband ? 320 : 160;
        return packet.array();
    }

    public byte[] extract(byte[] packet) {
        if (packet.length < RTP_HEADER + 2 || (packet[0] & 0xc0) != 0x80
                || (packet[1] & 0x7f) != payloadType)
            throw new IllegalArgumentException("Unexpected RTP header");
        int offset = RTP_HEADER + 4 * (packet[0] & 15);
        int end = packet.length;
        if ((packet[0] & 0x20) != 0) {
            int padding = packet[end - 1] & 255;
            if (padding == 0 || padding > end - offset)
                throw new IllegalArgumentException("Invalid RTP padding");
            end -= padding;
        }
        if ((packet[0] & 0x10) != 0) {
            if (end - offset < 4) throw new IllegalArgumentException("Truncated RTP extension");
            int words = ((packet[offset + 2] & 255) << 8) | (packet[offset + 3] & 255);
            offset += 4 + 4 * words;
        }
        if (end - offset < 2 || (packet[offset] & 15) != 0 || (packet[offset + 1] & 0x83) != 0)
            throw new IllegalArgumentException("Unsupported AMR payload layout");
        int bytes = frameBytes((packet[offset + 1] >> 3) & 15);
        if (bytes < 0 || end - offset != 2 + bytes)
            throw new IllegalArgumentException("Invalid AMR RTP payload length");
        return Arrays.copyOfRange(packet, offset + 1, end);
    }

    private int frameBytes(int type) {
        int[] bits = wideband ? WB_BITS : NB_BITS;
        if (type < bits.length) return (bits[type] + 7) / 8;
        if (type == 15 || (wideband && type == 14)) return 0;
        return -1;
    }
}
