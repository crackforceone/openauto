#include <QNetworkInterface>
#include <QThread>
#include "OpenautoLog.hpp"
#include "openauto/ResumeTiming.hpp"
#include "btservice/AndroidBluetoothServer.hpp"

namespace openauto
{
namespace btservice
{

AndroidBluetoothServer::AndroidBluetoothServer(openauto::configuration::IConfiguration::Pointer config)
    : rfcommServer_(std::make_unique<QBluetoothServer>(QBluetoothServiceInfo::RfcommProtocol, this))
    , socket_(nullptr)
    , config_(std::move(config))
    , socketInfoTimer_(new QTimer(this))
    , socketInfoRetries_(0)
    , pendingSocketInfo_(SocketInfoPending::None)
{
    connect(rfcommServer_.get(), &QBluetoothServer::newConnection, this, &AndroidBluetoothServer::onClientConnected);
    socketInfoTimer_->setSingleShot(true);
    connect(socketInfoTimer_, &QTimer::timeout, this, &AndroidBluetoothServer::processSocketInfoPending);
}

bool AndroidBluetoothServer::start(const QBluetoothAddress& address, uint16_t portNumber)
{
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] listening.";
    return rfcommServer_->listen(address, portNumber);
}

void AndroidBluetoothServer::onClientConnected()
{
    socket_ = rfcommServer_->nextPendingConnection();
    if(socket_ != nullptr)
    {
        OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Device Connected: " << socket_->peerName().toStdString();
        resume::mark(resume::kPhoneBluetooth);
        connect(socket_, SIGNAL(readyRead()), this, SLOT(readSocket()));
        socketInfoRetries_ = 0;
        pendingSocketInfo_ = SocketInfoPending::Request;
        processSocketInfoPending();
    }
    else
    {
        OPENAUTO_LOG(error) << "[AndroidBluetoothServer] received null socket during client connection.";
    }
}

bool AndroidBluetoothServer::writeProtoMessage(uint16_t messageType, google::protobuf::Message& message)
{
    QByteArray byteArray(message.SerializeAsString().c_str(), message.ByteSize());
    uint16_t messageLength = message.ByteSize();
    byteArray.prepend(messageType & 0x000000ff);
    byteArray.prepend((messageType & 0x0000ff00) >> 8);
    byteArray.prepend(messageLength & 0x000000ff);
    byteArray.prepend((messageLength & 0x0000ff00) >> 8);

    if(socket_->write(byteArray) != byteArray.length())
    {
        return false;
    }

    return true;
}

void AndroidBluetoothServer::writeSocketInfoRequest(const QString& ipAddr)
{
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Sending SocketInfoRequest.";

    btservice::proto::SocketInfoRequest socketInfoRequest;
    socketInfoRequest.set_ip_address(ipAddr.toStdString());
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] ipAddress: "<< ipAddr.toStdString();

    socketInfoRequest.set_port(5000);
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] port: "<< 5000;

    if(this->writeProtoMessage(1, socketInfoRequest))
    {
        OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Sent SocketInfoRequest.";
        resume::mark(resume::kSocketInfoSent);
    }
    else
    {
        OPENAUTO_LOG(error) << "[AndroidBluetoothServer] Error sending SocketInfoRequest.";
    }
}
void AndroidBluetoothServer::writeSocketInfoResponse(const QString& ipAddr)
{
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Sending SocketInfoResponse.";

    btservice::proto::SocketInfoResponse socketInfoResponse;
    socketInfoResponse.set_ip_address(ipAddr.toStdString());
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] ipAddress: "<< ipAddr.toStdString();

    socketInfoResponse.set_port(5000);
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] port: "<< 5000;

    socketInfoResponse.set_status(btservice::proto::Status::STATUS_SUCCESS);
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] status: "<< btservice::proto::Status::STATUS_SUCCESS;


    if(this->writeProtoMessage(7, socketInfoResponse))
    {
        OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Sent SocketInfoResponse.";
        resume::mark(resume::kSocketInfoSent);
    }
    else
    {
        OPENAUTO_LOG(error) << "[AndroidBluetoothServer] Error sending SocketInfoResponse.";
    }
}

void AndroidBluetoothServer::handleSocketInfoRequestResponse(QByteArray data)
{
    btservice::proto::SocketInfoResponse socketInfoResponse;
    socketInfoResponse.ParseFromArray(data, data.size());
    OPENAUTO_LOG(info) <<"[AndroidBluetoothServer] Received SocketInfoRequestResponse, status: "<<socketInfoResponse.status();
    if(socketInfoResponse.status() == 0)
    {
        // A status of 0 should be successful handshake (unless phone later reports an error, aw well)
        // save this phone so we can autoconnect to it next time
        config_->setLastBluetoothPair(socket_->peerAddress().toString().toStdString());
        config_->save();
    }
}


void AndroidBluetoothServer::handleSocketInfoRequest(QByteArray data)
{
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Reading SocketInfoRequest.";

    btservice::proto::SocketInfoRequest socketInfoRequest;
    
    socketInfoRetries_ = 0;
    pendingSocketInfo_ = SocketInfoPending::Response;
    processSocketInfoPending();
}

QString AndroidBluetoothServer::getWlan0IPv4() const
{
    QNetworkInterface iface = QNetworkInterface::interfaceFromName("wlan0");
    if(!iface.isValid())
    {
        return QString();
    }

    auto flags = iface.flags();
    if(!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning))
    {
        return QString();
    }

    const auto entries = iface.addressEntries();
    for(const auto& entry : entries)
    {
        if(entry.ip().protocol() == QAbstractSocket::IPv4Protocol && !entry.ip().isLoopback())
        {
            return entry.ip().toString();
        }
    }

    return QString();
}

void AndroidBluetoothServer::processSocketInfoPending()
{
    if(pendingSocketInfo_ == SocketInfoPending::None)
    {
        return;
    }

    const QString ipAddr = this->getWlan0IPv4();
    if(!ipAddr.isEmpty() && !resume::socketInfoAllowed())
    {
        // Hotspot is up, but dash holds the phone back after a resume until the audio chain is
        // rebuilt (bounded by dash). Telling the phone now would start the AA session early.
        resume::mark(resume::kSocketInfoHeld);
        socketInfoTimer_->start(200);
        return;
    }
    if(ipAddr.isEmpty())
    {
        ++socketInfoRetries_;
        if(socketInfoRetries_ % 20 == 0)
        {
            OPENAUTO_LOG(warning) << "[AndroidBluetoothServer] wlan0 not ready yet. Waiting to send SocketInfo...";
        }
        resume::mark(resume::kSocketInfoHeld);
        // Poll faster during a resume: this wait is on the critical path to the phone joining.
        socketInfoTimer_->start(resume::active() ? 200 : 500);
        return;
    }

    socketInfoRetries_ = 0;

    switch(pendingSocketInfo_)
    {
        case SocketInfoPending::Request:
            pendingSocketInfo_ = SocketInfoPending::None;
            writeSocketInfoRequest(ipAddr);
            break;
        case SocketInfoPending::Response:
            pendingSocketInfo_ = SocketInfoPending::None;
            writeSocketInfoResponse(ipAddr);
            break;
        case SocketInfoPending::None:
        default:
            break;
    }
}

void AndroidBluetoothServer::writeNetworkInfoMessage()
{
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Sending NetworkInfoMessage.";

    btservice::proto::NetworkInfo networkMessage;
    networkMessage.set_ssid(config_->getWifiSSID());
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] SSID: "<<config_->getWifiSSID();

    networkMessage.set_psk(config_->getWifiPassword());
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] PSKEY: (" << config_->getWifiPassword().size() << " characters, not logged)";

    if(config_->getWifiMAC().empty())
    {
        networkMessage.set_mac_addr(QNetworkInterface::interfaceFromName("wlan0").hardwareAddress().toStdString());
        OPENAUTO_LOG(info) << "[AndroidBluetoothServer] MAC: "<<QNetworkInterface::interfaceFromName("wlan0").hardwareAddress().toStdString();
    }
    else
    {
        networkMessage.set_mac_addr(config_->getWifiMAC());
        OPENAUTO_LOG(info) << "[AndroidBluetoothServer] MAC: "<< config_->getWifiMAC();
    }

    networkMessage.set_security_mode(btservice::proto::SecurityMode::WPA2_PERSONAL);
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Security: "<< btservice::proto::SecurityMode::WPA2_PERSONAL;

    networkMessage.set_ap_type(btservice::proto::AccessPointType::STATIC);
    OPENAUTO_LOG(info) << "[AndroidBluetoothServer] AP Type: "<< btservice::proto::AccessPointType::STATIC;


    if(this->writeProtoMessage(3, networkMessage))
    {
        OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Sent NetworkInfoMessage";
        resume::mark(resume::kCredentialsSent);
    }
    else
    {
        OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Error sending NetworkInfoMessage.";
    }
}

void AndroidBluetoothServer::handleUnknownMessage(int messageType, QByteArray data)
{
        OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Received unknown MessageType of "<<messageType;
        OPENAUTO_LOG(info) << "[AndroidBluetoothServer] Unknown Message Data: "<<data.toHex(' ').toStdString()  ;
}

void AndroidBluetoothServer::readSocket()
{
    if(!socket_)
    {
        return;
    }

    auto data = socket_->readAll();
    if(data.length() == 0)
    {
        return;
    }

    uint16_t messageType = (data[2] << 8) | data[3];
    switch(messageType)
    {
        case 1:
            handleSocketInfoRequest(data);
            break;
        case 2:
            writeNetworkInfoMessage();
            break;
        case 7:
            data.remove(0, 4);
            handleSocketInfoRequestResponse(data);
            break;
        default:
            data.remove(0, 4);
            handleUnknownMessage(messageType, data);
            break;
    }
}

}
}
