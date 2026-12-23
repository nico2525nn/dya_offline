// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.media.MediaCodec;
import android.media.MediaDataSource;
import android.media.MediaExtractor;
import android.media.MediaFormat;

import java.io.IOException;
import java.nio.ByteBuffer;

/** decodeAudioData: MP3 (or whatever the device decodes) to 16-bit PCM with MediaCodec. */
final class AudioDecoder {

    /** Gets the interleaved samples as they are decoded: megabytes that need not be in the Java heap. */
    interface Sink {
        /** How many samples will come, about. */
        void expect(int samples);
        /** size bytes from offset on, in a direct buffer. */
        void add(ByteBuffer out, int offset, int size);
    }

    /** What of the samples is the sound: count of them, from first on. */
    static final class Pcm {
        final int first, count, rate, channels;

        Pcm(int first, int count, int rate, int channels) {
            this.first = first;
            this.count = count;
            this.rate = rate;
            this.channels = channels;
        }
    }

    private AudioDecoder() { }

    /** Decodes the first audio track. The encoder delay and padding are trimmed, as in browsers. */
    static Pcm decode(byte[] data, Sink sink) throws IOException {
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
            return trim(run(ex, codec, fmt, sink), delay, padding);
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

    private static Pcm run(MediaExtractor ex, MediaCodec codec, MediaFormat fmt, Sink sink) throws IOException {
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        int samples = 0;
        int rate = fmt.getInteger(MediaFormat.KEY_SAMPLE_RATE);
        int channels = fmt.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
        if (fmt.containsKey(MediaFormat.KEY_DURATION)) {
            sink.expect((int) Math.min(1 << 28, (fmt.getLong(MediaFormat.KEY_DURATION) / 1e6 + .2) * rate * channels));
        }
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
                if (info.size > 0) sink.add(out, info.offset, info.size);
                samples += info.size / 2;
                codec.releaseOutputBuffer(ob, false);
                if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) break;
            }
        }
        return new Pcm(0, samples, rate, channels);
    }

    private static Pcm trim(Pcm p, int delayFrames, int paddingFrames) {
        int start = Math.min(p.count, delayFrames * p.channels);
        int end = Math.max(start, p.count - paddingFrames * p.channels);
        return new Pcm(start, end - start, p.rate, p.channels);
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
