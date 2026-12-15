package com.wkernel.acttest;

import android.app.Activity;
import android.graphics.Color;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

/** Fixed-size rows so scripted taps can find them: a 200px status line, then 100px buttons. */
final class Ui {
    static LinearLayout column(Activity a, int bg) {
        LinearLayout l = new LinearLayout(a);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setBackgroundColor(bg);
        return l;
    }

    static TextView status(Activity a, LinearLayout l, String text) {
        TextView t = new TextView(a);
        t.setTextSize(18);
        t.setTextColor(Color.BLACK);
        t.setText(text);
        l.addView(t, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 200));
        return t;
    }

    static void button(Activity a, LinearLayout l, String text, View.OnClickListener c) {
        Button b = new Button(a);
        b.setText(text);
        b.setOnClickListener(c);
        l.addView(b, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 100));
    }

    static void log(String s) {
        System.out.println("[acttest] " + s);
    }
}
