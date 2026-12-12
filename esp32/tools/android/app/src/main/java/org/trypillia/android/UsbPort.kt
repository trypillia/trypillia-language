package org.trypillia.android

import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import com.hoho.android.usbserial.driver.UsbSerialPort
import com.hoho.android.usbserial.driver.UsbSerialProber
import org.trypillia.drive.Port
import java.io.IOException

/** A [Port] for the Go FS1 client, backed by a USB serial adapter. */
class UsbPort private constructor(private val port: UsbSerialPort) : Port {
    private val buffer = ByteArray(BUFFER_SIZE)

    override fun read(size: Long): ByteArray {
        val length = minOf(size, buffer.size.toLong()).toInt()
        val count = port.read(buffer, length, READ_TIMEOUT_MS)
        return buffer.copyOf(count)
    }

    override fun write(data: ByteArray) {
        port.write(data, WRITE_TIMEOUT_MS)
    }

    override fun close() {
        try {
            port.close()
        } catch (_: IOException) {
        }
    }

    companion object {
        private const val BAUD_RATE = 115200
        private const val BUFFER_SIZE = 4096
        private const val READ_TIMEOUT_MS = 250
        private const val WRITE_TIMEOUT_MS = 2000

        fun open(usb: UsbManager, device: UsbDevice): UsbPort {
            val driver = UsbSerialProber.getDefaultProber().probeDevice(device)
                ?: throw IOException("No serial driver for this USB device")
            val connection = usb.openDevice(device)
                ?: throw IOException("Cannot open the USB device")
            val port = driver.ports[0]
            try {
                port.open(connection)
                port.setParameters(BAUD_RATE, 8, UsbSerialPort.STOPBITS_1, UsbSerialPort.PARITY_NONE)
                // Keep DTR and RTS low so the board's auto-reset circuit stays idle.
                port.setDTR(false)
                port.setRTS(false)
            } catch (e: Exception) {
                try {
                    port.close()
                } catch (_: IOException) {
                }
                connection.close()
                throw e
            }
            return UsbPort(port)
        }
    }
}
