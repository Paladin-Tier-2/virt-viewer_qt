#include "unique_fd.hpp"
#include "vm/dbus_peer.hpp"

#include "test_support.hpp"

#include <fcntl.h>
#include <gio/gio.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {

GSocketConnection *socketConnectionFromFd(int fd) {
    GError *error   = nullptr;
    GSocket *socket = g_socket_new_from_fd(fd, &error);
    if (socket == nullptr) {
        close(fd);
        const std::string message = error == nullptr ? "unknown GIO error" : error->message;
        if (error != nullptr) {
            g_error_free(error);
        }
        throw std::runtime_error(message);
    }

    GSocketConnection *connection = g_socket_connection_factory_create_connection(socket);
    g_object_unref(socket);
    return connection;
}

void testListenerClientAuthenticatesToQemuServer() {
    int sockets[2] = {-1, -1};
    CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);

    GDBusConnection *serverConnection = nullptr;
    GError *serverError               = nullptr;
    std::thread server([&] {
        GSocketConnection *stream = socketConnectionFromFd(sockets[1]);
        gchar *guid               = g_dbus_generate_guid();
        serverConnection = g_dbus_connection_new_sync(G_IO_STREAM(stream), guid,
                                                      G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER,
                                                      nullptr, nullptr, &serverError);
        g_free(guid);
        g_object_unref(stream);
    });

    GSocketConnection *clientStream = socketConnectionFromFd(sockets[0]);
    GError *clientError             = nullptr;
    GDBusConnection *clientConnection =
        vqt::newQemuListenerPeerClient(G_IO_STREAM(clientStream), &clientError);
    g_object_unref(clientStream);
    server.join();

    const std::string clientMessage = clientError == nullptr ? "" : clientError->message;
    const std::string serverMessage = serverError == nullptr ? "" : serverError->message;
    CHECK(clientConnection != nullptr);
    CHECK(serverConnection != nullptr);
    CHECK(clientMessage.empty());
    CHECK(serverMessage.empty());

    g_object_unref(clientConnection);
    g_object_unref(serverConnection);
    if (clientError != nullptr) {
        g_error_free(clientError);
    }
    if (serverError != nullptr) {
        g_error_free(serverError);
    }
}

void testUniqueFdTransfersAndClosesOwnership() {
    int descriptors[2] = {-1, -1};
    CHECK(pipe2(descriptors, O_CLOEXEC) == 0);
    const int ownedDescriptor = descriptors[0];
    {
        vqt::UniqueFd first(ownedDescriptor);
        vqt::UniqueFd second(std::move(first));
        CHECK(!first);
        CHECK(second.get() == ownedDescriptor);
    }

    errno = 0;
    CHECK(fcntl(ownedDescriptor, F_GETFD) == -1);
    CHECK(errno == EBADF);
    CHECK(close(descriptors[1]) == 0);
}

} // namespace

int main() {
    try {
        testListenerClientAuthenticatesToQemuServer();
        testUniqueFdTransfersAndClosesOwnership();
        return EXIT_SUCCESS;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
