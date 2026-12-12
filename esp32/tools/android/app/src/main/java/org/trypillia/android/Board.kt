package org.trypillia.android

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import android.os.Build
import android.util.Log
import android.provider.DocumentsContract
import org.trypillia.drive.Device
import org.trypillia.drive.Drive
import java.io.IOException
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.Executors

/**
 * The single board connection shared by the document provider and the
 * activities of this app.
 */
object Board {
    const val VENDOR_ID = 0x1a86
    const val PRODUCT_ID = 0x7523
    private const val ACTION_PERMISSION = "org.trypillia.android.USB_PERMISSION"
    private const val TAG = "TrypilliaBoard"

    private val lock = Any()
    private val worker = Executors.newSingleThreadExecutor()
    private val listeners = CopyOnWriteArrayList<() -> Unit>()
    private var app: Context? = null

    @Volatile
    private var device: Device? = null

    @Volatile
    var lastError: String? = null
        private set

    val isConnected: Boolean get() = device != null

    @Synchronized
    fun init(context: Context) {
        if (app != null) return
        val ctx = context.applicationContext
        app = ctx
        val filter = IntentFilter().apply {
            addAction(UsbManager.ACTION_USB_DEVICE_DETACHED)
            addAction(ACTION_PERMISSION)
        }
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                when (intent.action) {
                    UsbManager.ACTION_USB_DEVICE_DETACHED ->
                        if (intent.usbDevice()?.isBoard() == true) disconnect()
                    ACTION_PERMISSION ->
                        if (intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) connectAsync()
                }
            }
        }
        if (Build.VERSION.SDK_INT >= 33) {
            ctx.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED)
        } else {
            ctx.registerReceiver(receiver, filter)
        }
    }

    fun addListener(listener: () -> Unit) {
        listeners.add(listener)
    }

    fun removeListener(listener: () -> Unit) {
        listeners.remove(listener)
    }

    /** Looks for the board and connects to it without blocking the caller. */
    fun connectAsync() {
        worker.execute { connect() }
    }

    /** Connects on the calling thread; does nothing when already connected. */
    fun connect() {
        val ctx = app ?: return
        synchronized(lock) {
            if (device != null) return
            val usb = ctx.getSystemService(UsbManager::class.java)
            val usbDevice = usb.deviceList.values.firstOrNull { it.isBoard() }
            if (usbDevice == null) {
                Log.i(TAG, "No CH340 board among ${usb.deviceList.size} USB device(s)")
                lastError = null
            } else if (!usb.hasPermission(usbDevice)) {
                Log.i(TAG, "No USB permission yet, requesting it")
                requestPermission(ctx, usb, usbDevice)
                return
            } else {
                try {
                    Log.i(TAG, "Opening the serial port")
                    val port = UsbPort.open(usb, usbDevice)
                    try {
                        Log.i(TAG, "Starting the FS1 handshake")
                        device = Drive.open(port)
                        Log.i(TAG, "Connected")
                        // Folders that are already open have to be read again.
                        notifyFilesChanged()
                    } catch (e: Exception) {
                        port.close()
                        throw e
                    }
                    lastError = null
                } catch (e: Exception) {
                    Log.e(TAG, "Connection failed", e)
                    lastError = e.message ?: e.javaClass.simpleName
                }
            }
        }
        notifyStateChanged()
    }

    private fun requestPermission(ctx: Context, usb: UsbManager, usbDevice: UsbDevice) {
        val intent = Intent(ACTION_PERMISSION).setPackage(ctx.packageName)
        val flags = if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0
        usb.requestPermission(usbDevice, PendingIntent.getBroadcast(ctx, 0, intent, flags))
    }

    fun disconnect() {
        val dev = device ?: return
        device = null
        try {
            dev.close()
        } catch (_: Exception) {
        }
        notifyStateChanged()
    }

    /**
     * Runs [block] on the connected board. If the board stops answering the
     * connection is dropped, so the provider hides the root again.
     */
    fun <T> call(block: (Device) -> T): T {
        val dev = device ?: throw IOException("The board is not connected")
        try {
            return block(dev)
        } catch (e: Exception) {
            if (e.message?.startsWith("EIO") == true) verify(dev)
            throw e
        }
    }

    private fun verify(dev: Device) {
        try {
            dev.ping()
        } catch (_: Exception) {
            disconnect()
        }
    }

    fun notifyFilesChanged() {
        val uri = DocumentsContract.buildChildDocumentsUri(
            TrypilliaProvider.AUTHORITY,
            TrypilliaProvider.ROOT_DOC_ID,
        )
        app?.contentResolver?.notifyChange(uri, null)
    }

    private fun notifyStateChanged() {
        app?.contentResolver?.notifyChange(
            DocumentsContract.buildRootsUri(TrypilliaProvider.AUTHORITY),
            null,
        )
        listeners.forEach { it() }
    }

    private fun UsbDevice.isBoard() = vendorId == VENDOR_ID && productId == PRODUCT_ID

    @Suppress("DEPRECATION")
    private fun Intent.usbDevice(): UsbDevice? =
        if (Build.VERSION.SDK_INT >= 33) {
            getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice::class.java)
        } else {
            getParcelableExtra(UsbManager.EXTRA_DEVICE)
        }
}
