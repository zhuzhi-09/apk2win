package com.wkernel.acttest;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

public class MainActivity extends Activity {
    static int sCreated;
    private int mNewIntents;
    private int mSaves;
    private String mResult = "-";
    private String mRestored = "-";
    private TextView mStatus;

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        sCreated++;
        if (saved != null) {
            mRestored = "saves=" + saved.getInt("saves") + " result=" + saved.getString("result");
            mResult = saved.getString("result", "-");
        }
        Ui.log("Main onCreate #" + sCreated + " restored=" + mRestored);
        LinearLayout l = Ui.column(this, 0xFFE0F0FF);
        mStatus = Ui.status(this, l, "");
        Ui.button(this, l, "1 For result", new View.OnClickListener() {
            public void onClick(View v) {
                startActivityForResult(new Intent(MainActivity.this, PickActivity.class), 7);
            }
        });
        Ui.button(this, l, "2 Single top self", new View.OnClickListener() {
            public void onClick(View v) {
                startActivity(new Intent(MainActivity.this, MainActivity.class)
                        .addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP).putExtra("n", mNewIntents + 1));
            }
        });
        Ui.button(this, l, "3 Dialog", new View.OnClickListener() {
            public void onClick(View v) {
                startActivity(new Intent(MainActivity.this, DialogActivity.class));
            }
        });
        Ui.button(this, l, "4 Translucent", new View.OnClickListener() {
            public void onClick(View v) {
                startActivity(new Intent(MainActivity.this, TransActivity.class));
            }
        });
        Ui.button(this, l, "5 Second", new View.OnClickListener() {
            public void onClick(View v) {
                startActivity(new Intent(MainActivity.this, SecondActivity.class));
            }
        });
        Ui.button(this, l, "6 Recreate", new View.OnClickListener() {
            public void onClick(View v) {
                recreate();
            }
        });
        setContentView(l);
        show();
    }

    private void show() {
        mStatus.setText("MAIN created#" + sCreated + " newIntent=" + mNewIntents
                + "\nresult=" + mResult + "\nsaves=" + mSaves + "\nrestored: " + mRestored);
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        mNewIntents++;
        Ui.log("Main onNewIntent #" + mNewIntents + " n=" + intent.getIntExtra("n", -1));
        show();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        mResult = "rc=" + requestCode + " code=" + resultCode
                + " v=" + (data != null ? data.getIntExtra("v", -1) : -1);
        Ui.log("Main onActivityResult " + mResult);
        show();
    }

    @Override
    protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        mSaves++;
        out.putInt("saves", mSaves);
        out.putString("result", mResult);
        Ui.log("Main onSaveInstanceState #" + mSaves);
    }

    @Override
    protected void onResume() {
        super.onResume();
        Ui.log("Main onResume");
        show();
    }

    @Override
    protected void onPause() {
        super.onPause();
        Ui.log("Main onPause");
    }

    @Override
    protected void onStop() {
        super.onStop();
        Ui.log("Main onStop");
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        Ui.log("Main onDestroy");
    }
}
