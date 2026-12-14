#include "btservice/btservice.hpp"

namespace openauto
{
namespace btservice
{

btservice::btservice(openauto::configuration::IConfiguration::Pointer config)
    : androidBluetoothService_(cServicePortNumber)
    , androidBluetoothServer_(config)
    , btConnectProcess(nullptr)
    , config_(std::move(config))
{
    QBluetoothAddress address = this->getAdapterAddress();

    if(!androidBluetoothServer_.start(address, cServicePortNumber))
    {
        OPENAUTO_LOG(error) << "[btservice] Server start failed.";
        return;
    }

    OPENAUTO_LOG(info) << "[btservice] Listening for connections, address: " << address.toString().toStdString()
                       << ", port: " << cServicePortNumber;

    if(!androidBluetoothService_.registerService(address))
    {
        OPENAUTO_LOG(error) << "[btservice] Service registration failed.";
    }
    else
    {
        OPENAUTO_LOG(info) << "[btservice] Service registered, port: " << cServicePortNumber;
    }
    if(config_->getAutoconnectBluetooth())
        connectToBluetooth(QBluetoothAddress(QString::fromStdString(config_->getLastBluetoothPair())), address);
}

QBluetoothAddress btservice::getAdapterAddress() const
{
    QBluetoothAddress address;
    auto adapters = QBluetoothLocalDevice::allDevices();
    if(adapters.size() > 0)
    {
        address = adapters.at(0).address();
    }
    else
    {
        OPENAUTO_LOG(error) << "[btservice] No adapter found.";
    }
    return address;
}

void btservice::autoconnectLastDevice()
{
    if(!config_->getAutoconnectBluetooth())
    {
        OPENAUTO_LOG(info) << "[btservice] Bluetooth autoconnect is disabled in the settings, not reconnecting the phone.";
        return;
    }

    const auto lastPair = config_->getLastBluetoothPair();
    if(lastPair.empty())
    {
        OPENAUTO_LOG(info) << "[btservice] No previously paired phone saved, not reconnecting.";
        return;
    }

    const auto controller = this->getAdapterAddress();
    if(controller.isNull())
    {
        return;
    }

    OPENAUTO_LOG(info) << "[btservice] Autoconnecting last bluetooth device after resume.";
    connectToBluetooth(QBluetoothAddress(QString::fromStdString(lastPair)), controller);
}

void btservice::connectToBluetooth(QBluetoothAddress addr, QBluetoothAddress controller)
{
    // Update 07-12-22, with bluez update and krnbt, raspberry pi is behaving as expected. For this reason
    // the RPI specific code has been commented out. The commented out code (and comments below this one) 
    // exist as legacy now - in case there's a scenario where someone cannot update to krnbt or newer bluez.


    // The raspberry pi has a really tough time using bluetoothctl (or really anything) to connect to an Android phone
    // even though phone connecting to the pi is fine.
    // I found a workaround where you can make the pi attempt an rfcomm connection to the phone, and it connects immediately
    // This might require setting u+s on rfcomm though
    // Other computers with more sane bluetooth shouldn't have an issue using bluetoothctl

    // Update 01-10-21, latest firmware/package updates seem to have made bluetoothctl more stable
    // and it won't drop a connection anymore. Only issue, is that the connection will fail
    // if the desired target hasn't been "seen" yet
    // we can use hcitool to force the pi to recognize that we're trying to connect to a valid device.
    // this causes the target device to be "seen"
    // bluetoothctl can then connect as normal.
    // Why don't we just use rfcomm (as we had previously on pis)? Because an rfcomm initiated connection doesn't connect HFP, which breaks the use of
    // pi mic/speakers for android auto phone calls. bluetoothctl will connect all profiles.
    
#ifdef RPI
//    QString program = QString::fromStdString("sudo hcitool cc ")+addr.toString();
//    btConnectProcess = new QProcess();
//    OPENAUTO_LOG(info)<<"[btservice] Attempting to connect to last bluetooth device, "<<addr.toString().toStdString()<<" using hcitool/bluetoothctl hybrid";
//    btConnectProcess->start(program, QProcess::Unbuffered | QProcess::ReadWrite);
//    btConnectProcess->waitForFinished();
#endif
    if(btConnectProcess != nullptr)
    {
        OPENAUTO_LOG(info) << "[btservice] bluetoothctl connect still running, not starting another.";
        return;
    }

    // Not waited for: waitForFinished() blocked the Qt main thread (and with it the RFCOMM server
    // that handles the phone's connection) for as long as bluetoothctl ran, ~2 s.
    btConnectProcess = new QProcess();
    btConnectProcess->setProcessChannelMode(QProcess::SeparateChannels);
    OPENAUTO_LOG(info)<<"[btservice] Attempting to connect to last bluetooth device, "<<addr.toString().toStdString()<<" with bluetoothctl";
    QProcess* process = btConnectProcess;
    QObject::connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), process,
                     [this, process](int exitCode, QProcess::ExitStatus) {
                         OPENAUTO_LOG(info) << "[btservice] bluetoothctl finished, exit code " << exitCode;
                         if(btConnectProcess == process)
                         {
                             btConnectProcess = nullptr;
                         }
                         process->deleteLater();
                     });
    QObject::connect(process, &QProcess::errorOccurred, process, [this, process](QProcess::ProcessError error) {
        if(error == QProcess::FailedToStart)
        {
            OPENAUTO_LOG(error) << "[btservice] could not start bluetoothctl.";
            if(btConnectProcess == process)
            {
                btConnectProcess = nullptr;
            }
            process->deleteLater();
        }
    });
    process->start("bluetoothctl");
    process->write(QString("select %1\n").arg(controller.toString()).toUtf8());
    process->write(QString("connect %1\n").arg(addr.toString()).toUtf8());
    process->closeWriteChannel();
}
}
}
