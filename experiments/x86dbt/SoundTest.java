import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;

/** Plays two seconds of a tone, and says how the playing went on. Run with app_process. */
public final class SoundTest {
    public static void main(String[] args) throws Exception {
        android.os.Looper.prepareMainLooper();
        int rate = args.length > 0 ? Integer.parseInt(args[0]) : 44100;
        short[] tone = new short[rate / 10 * 2];
        AudioTrack t = new AudioTrack(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).build(),
            new AudioFormat.Builder().setSampleRate(rate).setEncoding(AudioFormat.ENCODING_PCM_16BIT).setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).build(), rate / 5 * 4, AudioTrack.MODE_STREAM, 0);
        t.play();
        long start = System.nanoTime(), done = 0;
        StringBuilder s = new StringBuilder();
        for (int k = 0; k < (args.length > 1 ? Integer.parseInt(args[1]) : 2) * 10; k++) {
            for (int i = 0; i < tone.length / 2; i++) tone[2 * i] = tone[2 * i + 1] = (short) (3000 * Math.sin(2 * Math.PI * 440 * (done + i) / rate));
            done += Math.max(0, t.write(tone, 0, tone.length, AudioTrack.WRITE_BLOCKING)) / 2;
            if (k % 4 == 3) s.append(" ").append((System.nanoTime() - start) / 1000000).append(" ms: ").append(t.getPlaybackHeadPosition() * 1000L / rate).append(" ms heard;");
        }
        int heard = t.getPlaybackHeadPosition();
        System.out.println((heard > rate ? "ok" : "FAILED") + s + " state " + t.getPlayState() + ", underruns " + t.getUnderrunCount());
        System.exit(0);
    }
}
