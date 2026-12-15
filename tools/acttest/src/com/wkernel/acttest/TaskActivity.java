package com.wkernel.acttest;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

public class TaskActivity extends Activity {
    private int mNewIntents;
    private TextView mStatus;

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Ui.log("Task onCreate");
        LinearLayout l = Ui.column(this, 0xFFFFD0E0);
        mStatus = Ui.status(this, l, "TASK newIntent=0");
        Ui.button(this, l, "1 Second", new View.OnClickListener() {
            public void onClick(View v) {
                startActivity(new Intent(TaskActivity.this, SecondActivity.class));
            }
        });
        setContentView(l);
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        mNewIntents++;
        Ui.log("Task onNewIntent #" + mNewIntents);
        mStatus.setText("TASK newIntent=" + mNewIntents);
    }
}
