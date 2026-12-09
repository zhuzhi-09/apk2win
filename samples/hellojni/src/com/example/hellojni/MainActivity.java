package com.example.hellojni;

import android.app.Activity;
import android.os.Bundle;
import android.os.SystemClock;
import android.widget.TextView;

public class MainActivity extends Activity {
    static {
        System.loadLibrary("hellojni");
    }

    /** Bound by symbol name: Java_com_example_hellojni_MainActivity_stringFromJNI. */
    public native String stringFromJNI();

    /** Bound via RegisterNatives in JNI_OnLoad. */
    public static native int add(int a, int b);

    /** Java string in, Java string out (GetStringUTFChars / malloc / NewStringUTF). */
    public static native String reverse(String s);

    /** Pure computation, for measuring the CPU backend. */
    public static native long fib(int n);

    /** pthreads: mutex, condvar, join, and a JNI call from a native thread. */
    public static native String threads(int n);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.main);
        final TextView text = findViewById(R.id.text);
        text.setText(stringFromJNI() + "\nadd(40, 2) = " + add(40, 2)
                + "\nreverse(\"apk2win\") = " + reverse("apk2win")
                + "\n" + threads(4));
        findViewById(R.id.run).setOnClickListener(v -> {
            long t0 = SystemClock.elapsedRealtime();
            long r = fib(30);
            long ms = SystemClock.elapsedRealtime() - t0;
            text.append("\nfib(30) = " + r + " in " + ms + " ms");
        });
    }
}
