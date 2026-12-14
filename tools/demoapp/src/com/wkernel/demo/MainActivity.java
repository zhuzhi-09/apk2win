package com.wkernel.demo;

import android.app.Activity;
import android.os.Bundle;
import android.view.View;
import android.widget.Button;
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
    }
}
