package com.example.hello;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

public class MainActivity extends Activity {
    private static final int REQUEST_EDIT = 1;
    private int clicks;
    private TextView text;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.main);
        text = findViewById(R.id.text);
        Button button = findViewById(R.id.button);
        button.setOnClickListener(v -> {
            clicks++;
            text.setText("Clicked " + clicks + " time(s)");
        });
        findViewById(R.id.open).setOnClickListener(
                v -> startActivityForResult(new Intent(this, EditActivity.class), REQUEST_EDIT));
        LinearLayout list = findViewById(R.id.list);
        for (int i = 1; i <= 40; i++) {
            TextView row = new TextView(this);
            row.setText("Row " + i);
            row.setTextSize(18);
            row.setPadding(0, 12, 0, 12);
            list.addView(row);
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode == REQUEST_EDIT && resultCode == RESULT_OK && data != null) {
            text.setText("Got: " + data.getStringExtra("message"));
        }
    }
}
