package com.wkernel.acttest;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.view.View;
import android.widget.LinearLayout;

public class SecondActivity extends Activity {
    static int sCreated;

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        sCreated++;
        Ui.log("Second onCreate #" + sCreated);
        LinearLayout l = Ui.column(this, 0xFFD0FFD0);
        Ui.status(this, l, "SECOND #" + sCreated);
        Ui.button(this, l, "1 Clear top to Main", new View.OnClickListener() {
            public void onClick(View v) {
                startActivity(new Intent(SecondActivity.this, MainActivity.class)
                        .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP));
            }
        });
        Ui.button(this, l, "2 Task (singleTask)", new View.OnClickListener() {
            public void onClick(View v) {
                startActivity(new Intent(SecondActivity.this, TaskActivity.class));
            }
        });
        setContentView(l);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        Ui.log("Second onDestroy #" + sCreated);
    }
}
