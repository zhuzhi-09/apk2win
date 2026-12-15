package com.wkernel.acttest;

import android.app.Activity;
import android.os.Bundle;
import android.view.View;
import android.widget.LinearLayout;

public class DialogActivity extends Activity {
    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Ui.log("Dialog onCreate");
        setTitle("A dialog activity");
        LinearLayout l = Ui.column(this, 0xFFFFFFFF);
        Ui.status(this, l, "DIALOG: the main screen stays visible behind me");
        Ui.button(this, l, "Close", new View.OnClickListener() {
            public void onClick(View v) {
                finish();
            }
        });
        setContentView(l);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        Ui.log("Dialog onDestroy");
    }
}
