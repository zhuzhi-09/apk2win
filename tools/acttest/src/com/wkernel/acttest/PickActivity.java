package com.wkernel.acttest;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.view.View;
import android.widget.LinearLayout;

public class PickActivity extends Activity {
    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Ui.log("Pick onCreate");
        LinearLayout l = Ui.column(this, 0xFFFFF0C0);
        Ui.status(this, l, "PICK: choose a value");
        Ui.button(this, l, "1 Pick 42", new View.OnClickListener() {
            public void onClick(View v) {
                setResult(RESULT_OK, new Intent().putExtra("v", 42));
                finish();
            }
        });
        setContentView(l);
    }
}
