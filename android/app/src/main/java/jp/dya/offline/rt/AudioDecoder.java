// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.media.MediaCodec;
import android.media.MediaDataSource;
import android.media.MediaExtractor;
import android.media.MediaFormat;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.ShortBuffer;
import java.util.Arrays;

/** decodeAudioData: MP3 (or whatever the device decodes) to 16-bit PCM with MediaCodec. */
final class AudioDecoder {

    /** Interleaved samples. */
    static final class Pcm {
        final short[] samples;
        final int rate, channels;

        Pcm(short[] samples, int rate, int channels) {
            this.samples = samples;
            this.rate = rate;
            this.channels = channels;
        }
    }

    private AudioDecoder() { }

    /** Decodes the first audio track. The encoder delay and padding are trimmed, as in browsers. */
    static Pcm decode(byte[] data) throws IOException {
        MediaExtractor ex = new MediaExtractor();
        MediaCodec codec = null;
        try {
            ex.setDataSource(new Bytes(data));
            MediaFormat fmt = selectAudio(ex);
            int delay = frames(fmt, "encoder-delay"), padding = frames(fmt, "encoder-padding");
            // Since Android 10 the decoder trims the delay and padding itself when the format carries
            // them; it gets them as 0 and they are trimmed once, below. Trimmed twice, every part of
            // the sound sprite started ~25-38 ms late and ended with the start of the next part.
            fmt.setInteger("encoder-delay", 0);
            fmt.setInteger("encoder-padding", 0);
            codec = MediaCodec.createDecoderByType(fmt.getString(MediaFormat.KEY_MIME));
            codec.configure(fmt, null, null, 0);
            codec.start();
            return trim(run(ex, codec, fmt), delay, padding);
        } catch (IllegalStateException | IllegalArgumentException e) {   // MediaCodec's own failures
            throw new IOException("cannot decode", e);
        } finally {
            if (codec != null) codec.release();
            ex.release();
        }
    }

    private static int frames(MediaFormat fmt, String key) {
        return fmt.containsKey(key) ? Math.max(0, fmt.getInteger(key)) : 0;
    }

    private static MediaFormat selectAudio(MediaExtractor ex) throws IOException {
        for (int i = 0; i < ex.getTrackCount(); i++) {
            MediaFormat f = ex.getTrackFormat(i);
            String mime = f.getString(MediaFormat.KEY_MIME);
            if (mime != null && mime.startsWith("audio/")) {
                ex.selectTrack(i);
                return f;
            }
        }
        throw new IOException("no audio track");
    }

    private static Pcm run(MediaExtractor ex, MediaCodec codec, MediaFormat fmt) throws IOException {
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        ShortBuffer pcm = ShortBuffer.allocate(1 << 20);
        int rate = fmt.getInteger(MediaFormat.KEY_SAMPLE_RATE);
        int channels = fmt.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
        for (boolean fed = false; ; ) {
            int ib = fed ? -1 : codec.dequeueInputBuffer(10000);
            if (ib >= 0) {
                int n = ex.readSampleData(codec.getInputBuffer(ib), 0);
                fed = n < 0;
                codec.queueInputBuffer(ib, 0, Math.max(0, n), fed ? 0 : ex.getSampleTime(), fed ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
                ex.advance();
            }
            int ob = codec.dequeueOutputBuffer(info, 10000);
            if (ob == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                rate = codec.getOutputFormat().getInteger(MediaFormat.KEY_SAMPLE_RATE);
                channels = codec.getOutputFormat().getInteger(MediaFormat.KEY_CHANNEL_COUNT);
            } else if (ob >= 0) {
                ByteBuffer out = codec.getOutputBuffer(ob);
                if (info.size > 0 && out == null) throw new IOException("the decoder gave no buffer");
                if (info.size > 0) pcm = append(pcm, out, info);
                codec.releaseOutputBuffer(ob, false);
                if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) break;
            }
        }
        short[] samples = new short[pcm.position()];
        pcm.flip();
        pcm.get(samples);
        return new Pcm(samples, rate, channels);
    }

    private static ShortBuffer append(ShortBuffer pcm, ByteBuffer out, MediaCodec.BufferInfo info) {
        out.position(info.offset);
        out.limit(info.offset + info.size);
        ShortBuffer s = out.order(ByteOrder.nativeOrder()).asShortBuffer();
        if (pcm.remaining() < s.remaining()) {
            ShortBuffer bigger = ShortBuffer.allocate(Math.max(pcm.capacity() * 2, pcm.position() + s.remaining()));
            pcm.flip();
            bigger.put(pcm);
            pcm = bigger;
        }
        return pcm.put(s);
    }

    private static Pcm trim(Pcm p, int delayFrames, int paddingFrames) {
        int start = Math.min(p.samples.length, delayFrames * p.channels);
        int end = Math.max(start, p.samples.length - paddingFrames * p.channels);
        return new Pcm(Arrays.copyOfRange(p.samples, start, end), p.rate, p.channels);
    }

    private static final class Bytes extends MediaDataSource {
        private final byte[] data;

        Bytes(byte[] data) { this.data = data; }

        @Override public int readAt(long pos, byte[] buf, int off, int size) {
            if (pos >= data.length) return -1;
            int n = (int) Math.min(size, data.length - pos);
            System.arraycopy(data, (int) pos, buf, off, n);
            return n;
        }
        @Override public long getSize() { return data.length; }
        @Override public void close() { }
    }
}
