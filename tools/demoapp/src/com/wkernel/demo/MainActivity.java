package com.wkernel.demo;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Picture;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.TextView;

public class MainActivity extends Activity {
    private int taps = 0;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.main);

        final TextView counter = (TextView) findViewById(R.id.counter);
        Button btn = (Button) findViewById(R.id.tap_btn);
        btn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                taps++;
                counter.setText("Taps: " + taps);
                System.out.println("[demo] Taps: " + taps);
            }
        });
        addHardwareBitmaps();
    }

    /**
     * Hardware bitmaps both ways: an uploaded copy (Bitmap.copy(HARDWARE)) on the left and one
     * rendered from a Picture (Bitmap.createBitmap(Picture)) on the right.
     */
    private void addHardwareBitmaps() {
        FrameLayout root = (FrameLayout) findViewById(android.R.id.content);
        int size = 160;
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        try {
            Bitmap sw = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888);
            Canvas c = new Canvas(sw);
            c.drawColor(Color.rgb(37, 99, 235));
            p.setColor(Color.rgb(250, 204, 21));
            c.drawCircle(size / 2f, size / 2f, size / 3f, p);
            Bitmap hw = sw.copy(Bitmap.Config.HARDWARE, false);
            System.out.println("[demo] copy(HARDWARE): " + (hw == null ? "null" : hw.getConfig()));
            add(root, hw, Gravity.BOTTOM | Gravity.LEFT, size);
        } catch (Throwable t) {
            System.out.println("[demo] copy(HARDWARE) failed: " + t);
        }
        try {
            Picture pic = new Picture();
            Canvas c = pic.beginRecording(size, size);
            c.drawColor(Color.rgb(22, 163, 74));
            p.setColor(Color.WHITE);
            p.setStrokeWidth(16);
            c.drawLine(0, 0, size, size, p);
            c.drawLine(size, 0, 0, size, p);
            pic.endRecording();
            Bitmap hw = Bitmap.createBitmap(pic);
            System.out.println("[demo] createBitmap(Picture): " + (hw == null ? "null" : hw.getConfig()));
            add(root, hw, Gravity.BOTTOM | Gravity.RIGHT, size);
        } catch (Throwable t) {
            System.out.println("[demo] createBitmap(Picture) failed: " + t);
        }
    }

    private void add(FrameLayout root, Bitmap b, int gravity, int size) {
        if (b == null) return;
        ImageView v = new ImageView(this);
        v.setImageBitmap(b);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(size, size, gravity);
        lp.bottomMargin = 160;
        lp.leftMargin = lp.rightMargin = 40;
        root.addView(v, lp);
    }
}
