import android.media.MediaCodec;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import java.nio.ByteBuffer;

/** Decodes the first track of each file named, and says how much came out. Run with app_process. */
public final class CodecTest {
    static void decode(String file) throws Exception {
        MediaExtractor in = new MediaExtractor();
        in.setDataSource(file);
        MediaFormat format = in.getTrackFormat(0);
        String mime = format.getString(MediaFormat.KEY_MIME);
        in.selectTrack(0);
        MediaCodec codec = MediaCodec.createDecoderByType(mime);
        codec.configure(format, null, null, 0);
        codec.start();
        long bytes = 0, nonzero = 0, last = 0, start = System.nanoTime();
        int frames = 0;
        boolean fed = false;
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        while (true) {
            if (System.nanoTime() - start > 20_000_000_000L) throw new Exception("no end after 20 s, " + frames + " buffers");
            if (!fed) {
                int i = codec.dequeueInputBuffer(2000);
                if (i >= 0) {
                    int n = in.readSampleData(codec.getInputBuffer(i), 0);
                    fed = n < 0;
                    codec.queueInputBuffer(i, 0, Math.max(n, 0), Math.max(in.getSampleTime(), 0), fed ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
                    in.advance();
                }
            }
            int o = codec.dequeueOutputBuffer(info, 2000);
            if (o < 0) continue;
            ByteBuffer b = codec.getOutputBuffer(o);
            if (b != null && info.size > 0) {
                frames++;
                bytes += info.size;
                last = info.presentationTimeUs;
                for (int k = info.offset; k < info.offset + info.size; k += 97) if (b.get(k) != 0) nonzero++;
            }
            codec.releaseOutputBuffer(o, false);
            if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) break;
        }
        System.out.println((frames > 0 && nonzero > 0 ? "ok " : "FAILED ") + mime + " by " + codec.getName() + ": " + frames + " buffers, " + bytes + " bytes, up to " + last / 1000 + " ms, in " + (System.nanoTime() - start) / 1000000 + " ms");
        codec.release();
        in.release();
    }

    public static void main(String[] args) {
        for (String f : args)
            try { decode(f); } catch (Throwable t) { System.out.println("FAILED " + f + ": " + t); }
        System.exit(0);
    }
}
