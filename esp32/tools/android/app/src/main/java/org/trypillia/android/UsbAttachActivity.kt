package org.trypillia.android

import android.app.Activity
import android.os.Bundle

/**
 * Started by the system when a CH340 board is plugged in. Launching through
 * the attach intent also grants this app access to the device, so the
 * connection can be made without a permission dialog.
 */
class UsbAttachActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        Board.init(this)
        Board.connectAsync()
        finish()
    }
}
