package com.wkernel.acttest;

import android.app.Activity;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.LinearLayout;

/** Translucent full-screen window: a panel at the bottom, the rest shows what is below. */
public class TransActivity extends Activity {
    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Ui.log("Trans onCreate");
        FrameLayout f = new FrameLayout(this);
        LinearLayout l = Ui.column(this, 0xC0FF8000);
        Ui.status(this, l, "TRANSLUCENT panel");
        Ui.button(this, l, "Close", new View.OnClickListener() {
            public void onClick(View v) {
                finish();
            }
        });
        f.addView(l, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, 300, Gravity.BOTTOM));
        setContentView(f);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        Ui.log("Trans onDestroy");
    }
}
