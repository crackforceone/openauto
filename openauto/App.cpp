/*
*  This file is part of openauto project.
*  Copyright (C) 2018 f1x.studio (Michal Szwaj)
*
*  openauto is free software: you can redistribute it and/or modify
*  it under the terms of the GNU General Public License as published by
*  the Free Software Foundation; either version 3 of the License, or
*  (at your option) any later version.

*  openauto is distributed in the hope that it will be useful,
*  but WITHOUT ANY WARRANTY; without even the implied warranty of
*  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
*  GNU General Public License for more details.
*
*  You should have received a copy of the GNU General Public License
*  along with openauto. If not, see <http://www.gnu.org/licenses/>.
*/

#include <thread>
#include "aasdk/USB/AOAPDevice.hpp"
#include "aasdk/TCP/TCPEndpoint.hpp"
#include "openauto/App.hpp"
#include "OpenautoLog.hpp"
#include "openauto/ResumeTiming.hpp"

namespace openauto
{

App::App(boost::asio::io_service& ioService, aasdk::usb::USBWrapper& usbWrapper, aasdk::tcp::ITCPWrapper& tcpWrapper, openauto::service::IAndroidAutoEntityFactory& androidAutoEntityFactory,
         aasdk::usb::IUSBHub::Pointer usbHub, aasdk::usb::IConnectedAccessoriesEnumerator::Pointer connectedAccessoriesEnumerator)
    : ioService_(ioService)
    , usbWrapper_(usbWrapper)
    , tcpWrapper_(tcpWrapper)
    , strand_(ioService_)
    , androidAutoEntityFactory_(androidAutoEntityFactory)
    , usbHub_(std::move(usbHub))
    , acceptor_(ioService_, boost::asio::ip::tcp::endpoint(boost::asio::ip::tcp::v4(), 5000))
    , wirelessWatchdog_(ioService_)
    , wirelessWatchdogActive_(false)
    , wirelessAcceptPending_(false)
    , wirelessAcceptGeneration_(0)
    , suspended_(false)
    , connectedAccessoriesEnumerator_(std::move(connectedAccessoriesEnumerator))
    , isStopped_(false)
{

}

void App::waitForDevice(bool enumerate)
{
    this->waitForUSBDevice();
    this->waitForWirelessDevice();
    this->startWirelessWatchdog();

    if(enumerate)
    {
        strand_.dispatch([this, self = this->shared_from_this()]() {
            this->enumerateDevices();
        });
    }
}

void App::start(aasdk::tcp::ITCPEndpoint::SocketPointer socket)
{
    OPENAUTO_LOG(info) << "[App] Wireless Device connected.";
    resume::mark(resume::kPhoneTcp);

    strand_.dispatch([this, self = this->shared_from_this(), socket = std::move(socket)]() mutable {
        if(androidAutoEntity_ != nullptr)
        {
            tcpWrapper_.close(*socket);
            OPENAUTO_LOG(warning) << "[App] android auto entity is still running.";
            return;
        }

        try
        {
            usbHub_->cancel();
            connectedAccessoriesEnumerator_->cancel();

            auto tcpEndpoint(std::make_shared<aasdk::tcp::TCPEndpoint>(tcpWrapper_, std::move(socket)));
            androidAutoEntity_ = androidAutoEntityFactory_.create(std::move(tcpEndpoint));
            androidAutoEntity_->start(*this);
        }
        catch(const aasdk::error::Error& error)
        {
            OPENAUTO_LOG(error) << "[App] TCP AndroidAutoEntity create error: " << error.what();

            androidAutoEntity_.reset();
            this->waitForDevice();
        }
    });
}

void App::stop()
{
    strand_.dispatch([this, self = this->shared_from_this()]() {
        isStopped_ = true;
        connectedAccessoriesEnumerator_->cancel();
        usbHub_->cancel();

        if(androidAutoEntity_ != nullptr)
        {
            androidAutoEntity_->stop();
            androidAutoEntity_.reset();
        }
    });
}

void App::aoapDeviceHandler(aasdk::usb::DeviceHandle deviceHandle)
{
    OPENAUTO_LOG(info) << "[App] USB Device connected.";

    if(androidAutoEntity_ != nullptr)
    {
        OPENAUTO_LOG(warning) << "[App] android auto entity is still running.";
        return;
    }

    try
    {
        connectedAccessoriesEnumerator_->cancel();

        auto aoapDevice(aasdk::usb::AOAPDevice::create(usbWrapper_, ioService_, deviceHandle));
        androidAutoEntity_ = androidAutoEntityFactory_.create(std::move(aoapDevice));
        androidAutoEntity_->start(*this);
    }
    catch(const aasdk::error::Error& error)
    {
        OPENAUTO_LOG(error) << "[App] USB AndroidAutoEntity create error: " << error.what();

        androidAutoEntity_.reset();
        this->waitForDevice();
    }
}

void App::enumerateDevices()
{
    auto promise = aasdk::usb::IConnectedAccessoriesEnumerator::Promise::defer(strand_);
    promise->then([this, self = this->shared_from_this()](auto result) {
            OPENAUTO_LOG(info) << "[App] Devices enumeration result: " << result;
        },
        [this, self = this->shared_from_this()](auto e) {
            OPENAUTO_LOG(error) << "[App] Devices enumeration failed: " << e.what();
        });

    connectedAccessoriesEnumerator_->enumerate(std::move(promise));
}

void App::waitForUSBDevice()
{
    OPENAUTO_LOG(info) << "[App] Waiting for USB device...";

    auto promise = aasdk::usb::IUSBHub::Promise::defer(strand_);
    promise->then(std::bind(&App::aoapDeviceHandler, this->shared_from_this(), std::placeholders::_1),
                  std::bind(&App::onUSBHubError, this->shared_from_this(), std::placeholders::_1));
    usbHub_->start(std::move(promise));
}

void App::waitForWirelessDevice()
{
    if(!acceptor_.is_open())
    {
        // Closed for suspend (or a failed reset): the resume path / watchdog reopens it.
        OPENAUTO_LOG(info) << "[App] Wireless listener is closed, not accepting.";
        return;
    }

    if(wirelessAcceptPending_)
    {
        return;
    }

    OPENAUTO_LOG(info) << "[App] Waiting for Wireless device...";

    auto socket = std::make_shared<boost::asio::ip::tcp::socket>(ioService_);
    const auto generation = ++wirelessAcceptGeneration_;
    wirelessAcceptPending_ = true;
    // On the strand: the handler shares state with resetWirelessListener() and the watchdog.
    acceptor_.async_accept(*socket, strand_.wrap([this, self = this->shared_from_this(), socket, generation](const boost::system::error_code &ec) {
        if(generation != wirelessAcceptGeneration_)
        {
            // Superseded by a listener reset. If it still got a connection (cancel raced with
            // the phone connecting), use it rather than dropping the phone.
            if(!ec)
            {
                this->start(socket);
            }
            return;
        }
        wirelessAcceptPending_ = false;
        if(ec)
        {
            if(ec == boost::asio::error::operation_aborted || ec == boost::asio::error::bad_descriptor || !acceptor_.is_open())
            {
                // Listener cancelled or closed on purpose. Re-arming here would spin on the
                // closed socket (it did: thousands of "Bad file descriptor" per second at suspend).
                return;
            }
            OPENAUTO_LOG(error) << "[App] Wireless accept error: " << ec.message();
            this->waitForWirelessDevice();
            return;
        }
        this->start(socket);
    }));
}

void App::startWirelessWatchdog()
{
    if(wirelessWatchdogActive_)
    {
        return;
    }
    wirelessWatchdogActive_ = true;

    auto self = this->shared_from_this();
    wirelessWatchdog_.expires_from_now(boost::posix_time::seconds(5));
    wirelessWatchdog_.async_wait(strand_.wrap([this, self](const boost::system::error_code& ec) {
        if(ec || isStopped_)
        {
            wirelessWatchdogActive_ = false;
            return;
        }

        if(androidAutoEntity_ == nullptr && !wirelessAcceptPending_ && !suspended_)
        {
            OPENAUTO_LOG(info) << "[App] Wireless accept not pending. Restarting listener.";
            this->resetWirelessListener();
            this->waitForWirelessDevice();
        }

        wirelessWatchdogActive_ = false;
        this->startWirelessWatchdog();
    }));
}

void App::prepareForSuspend()
{
    strand_.dispatch([this, self = this->shared_from_this()]() {
        suspended_ = true;
        boost::system::error_code ec;
        acceptor_.cancel(ec);
        acceptor_.close(ec);
        if(androidAutoEntity_ != nullptr)
        {
            OPENAUTO_LOG(info) << "[App] Stopping AndroidAutoEntity for suspend.";
            androidAutoEntity_->stop();
            androidAutoEntity_.reset();
        }
        OPENAUTO_LOG(info) << "[App] Wireless listener closed for suspend.";
    });
}

void App::restartWirelessAfterResume()
{
    strand_.dispatch([this, self = this->shared_from_this()]() {
        suspended_ = false;
        if(androidAutoEntity_ != nullptr)
        {
            // A session came up before the resume signal was handled: leave it alone.
            return;
        }
        // The acceptor binds 0.0.0.0:5000, so this does not depend on wlan0 being up.
        this->resetWirelessListener();
        this->waitForWirelessDevice();
        if(acceptor_.is_open())
        {
            resume::mark(resume::kListenerOpen);
        }
    });
}

void App::resetWirelessListener()
{
    boost::system::error_code ec;
    // Invalidate the accept in flight (its handler sees a stale generation) so that a failed
    // reopen below leaves "not pending" behind and the watchdog retries.
    ++wirelessAcceptGeneration_;
    wirelessAcceptPending_ = false;
    acceptor_.cancel(ec);
    acceptor_.close(ec);

    acceptor_.open(boost::asio::ip::tcp::v4(), ec);
    if(ec)
    {
        OPENAUTO_LOG(error) << "[App] Failed to open wireless acceptor: " << ec.message();
        return;
    }

    acceptor_.set_option(boost::asio::socket_base::reuse_address(true), ec);
    if(ec)
    {
        OPENAUTO_LOG(error) << "[App] Failed to set reuse_address: " << ec.message();
        return;
    }

    acceptor_.bind(boost::asio::ip::tcp::endpoint(boost::asio::ip::tcp::v4(), 5000), ec);
    if(ec)
    {
        OPENAUTO_LOG(error) << "[App] Failed to bind wireless acceptor: " << ec.message();
        return;
    }

    acceptor_.listen(boost::asio::socket_base::max_listen_connections, ec);
    if(ec)
    {
        OPENAUTO_LOG(error) << "[App] Failed to listen on wireless acceptor: " << ec.message();
        return;
    }

    OPENAUTO_LOG(info) << "[App] Wireless listener reset after resume.";
}

void App::onAndroidAutoQuit()
{
    strand_.dispatch([this, self = this->shared_from_this()]() {
        OPENAUTO_LOG(info) << "[App] quit.";

        androidAutoEntity_->stop();
        androidAutoEntity_.reset();

        if(!isStopped_)
        {
            this->waitForDevice();
        }
    });
}

void App::onUSBHubError(const aasdk::error::Error& error)
{
    OPENAUTO_LOG(error) << "[App] usb hub error: " << error.what();

    if(error != aasdk::error::ErrorCode::OPERATION_ABORTED &&
       error != aasdk::error::ErrorCode::OPERATION_IN_PROGRESS)
    {
        this->waitForDevice();
    }
}

}
