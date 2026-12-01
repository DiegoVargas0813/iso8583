#include <iostream>
#include <cerrno>
#include <string>
#include <cstdlib>
#include <thread>
#include <system_error>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include "../include/logger.hpp"

// Networking Libraries
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>

using namespace std;

Logger logger;

int connect_authorizer(const sockaddr_in& authAddr) {

    // 1. Create a TCP socket.
    int authorizerSocket = socket(AF_INET, SOCK_STREAM, 0);

    if (authorizerSocket == -1) {
        perror("Authorizer socket");
        return -1;
    }

    // 2. Connect to the authorizer using its address.
    if (connect(authorizerSocket,
                reinterpret_cast<const sockaddr*>(&authAddr),
                sizeof(authAddr)) == -1) {

        perror("Authorizer connect");

        // The connection failed, so release the socket.
        close(authorizerSocket);

        return -1;
    }

    std::cout << "Connected to authorizer!" << std::endl;

    return authorizerSocket;
}

// --------------------------------------------------
// Send all bytes through a socket.
// Returns true if every byte was sent,
// or false if an error occurs.
// --------------------------------------------------
bool send_all(int socket, const char* data, size_t length) {

    // Keep track of how many bytes have been sent.
    size_t totalSent = 0;

    // Continue until every byte has been sent.
    while (totalSent < length) {

        // Try to send the remaining bytes.
        ssize_t bytesSent = send(
            socket,
            data + totalSent,
            length - totalSent,
            MSG_NOSIGNAL
        );

        // A negative result indicates an error.
        if (bytesSent == -1) {

            // Interrupted system calls can be retried.
            if (errno == EINTR) {
                continue;
            }

            perror("send");
            return false;
        }

        // A zero result means no progress was made.
        if (bytesSent == 0) {
            std::cerr << "send returned 0. Connection may be closed."
                      << std::endl;
            return false;
        }

        // Update the number of bytes successfully sent.
        totalSent += static_cast<size_t>(bytesSent);
    }

    return true;
}

// --------------------------------------------------
// Forward data in both directions between the client
// and the authorizer.
// Returns when either side disconnects or an error occurs.
// --------------------------------------------------
void relay_data(int clientSocket, int authorizerSocket) {

    // Buffer used to temporarily store received bytes.
    // We do not interpret or modify these bytes.
    char buffer[4096];

    // Describe the two sockets that poll() must monitor.
    pollfd sockets[2]{};

    // First socket: client.
    sockets[0].fd = clientSocket;
    sockets[0].events = POLLIN;

    // Second socket: authorizer.
    sockets[1].fd = authorizerSocket;
    sockets[1].events = POLLIN;

    std::cout << "Starting bidirectional relay..."
              << std::endl;

    // Keep forwarding data while the session is active.
    while (true) {

        // Wait until at least one socket has an event.
        int result = poll(sockets, 2, -1);

        if (result == -1) {

            // Retry if the system call was interrupted.
            if (errno == EINTR) {
                continue;
            }

            perror("poll");
            break;
        }

        // Check the client socket.
        if (sockets[0].revents & (POLLIN | POLLHUP)) {

            ssize_t bytesReceived = recv(
                clientSocket,
                buffer,
                sizeof(buffer),
                0
            );

            if (bytesReceived > 0) {

                // Forward client data to the authorizer.
                if (!send_all(
                        authorizerSocket,
                        buffer,
                        static_cast<size_t>(bytesReceived))) {
                    break;
                }

            } else if (bytesReceived == 0) {

                // recv() returning 0 means the client disconnected.
                std::cout << "Client disconnected."
                          << std::endl;
                break;

            } else {

                if (errno == EINTR) {
                    continue;
                }

                
                logger.log("Worker","recv from client");
                break;
            }
        }

        // Check the authorizer socket.
        if (sockets[1].revents & (POLLIN | POLLHUP)) {

            ssize_t bytesReceived = recv(
                authorizerSocket,
                buffer,
                sizeof(buffer),
                0
            );

            if (bytesReceived > 0) {

                // Forward authorizer data back to the client.
                if (!send_all(
                        clientSocket,
                        buffer,
                        static_cast<size_t>(bytesReceived))) {
                    break;
                }

            } else if (bytesReceived == 0) {

                // recv() returning 0 means the authorizer disconnected.
                logger.log("","Authorizer disconnected.");
                break;

            } else {

                if (errno == EINTR) {
                    continue;
                }

                
                perror("recv from authorizer");
                break;
            }
        }

        // Check for socket errors or invalid descriptors.
        if ((sockets[0].revents & (POLLERR | POLLNVAL)) ||
            (sockets[1].revents & (POLLERR | POLLNVAL))) {

            std::cerr << "Socket error detected by poll()."
                      << std::endl;
            break;
        }
    }

    std::cout << "Relay session ended." << std::endl;
}

int parse_address(const string& input, sockaddr_in& addr, const string& label ){
    size_t separator = input.find(':');

    // Validate separator exists and is not at either end of the input.
    if(separator == string::npos || separator == 0 ||  separator == input.size() -1 || input.find(':', separator + 1) != std::string::npos){

        cerr << "Invalid " << label  << " address format: " << input << endl;
        return false;
    }

    // Extract the IP and Port
    string ip = input.substr(0, separator); //Everything before separator
    string portText = input.substr(separator + 1); //Everything after separator.


    // Conver the port from text to integer
    char* end = nullptr;
    errno = 0;

    long port = strtol(portText.c_str(), &end, 10);

    // Validate the port
    if (errno == ERANGE || end == portText.c_str() || *end != '\0' || port < 1 || port > 65545){
        cerr << "Invalid port in " << label << " address: " << portText << std::endl;
        return false;
    }

    // Initialize the IPv4 address structure.
    addr = {};

    addr.sin_family = AF_INET;

    // Convert the textual IP address into binary format.
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {

        std::cerr << "Invalid IPv4 address in "
                  << label << ": " << ip << std::endl;
        return false;
    }

    // Convert the port into network byte order.
    addr.sin_port = htons(static_cast<uint16_t>(port));

    return true;

}


// --------------------------------------------------
// Handle an individual client session.
// Each session runs in its own worker thread.
// --------------------------------------------------
void handle_session(int clientSocket, sockaddr_in authAddr) {

    logger.log("Listener","Client session started.");

    // Establish a dedicated authorizer connection.
    int authorizerSocket = connect_authorizer(authAddr);

    // If the connection fails, close the client socket
    // and terminate only this session.
    if (authorizerSocket == -1) {

        std::cerr << "Could not connect to authorizer."
                  << std::endl;

        close(clientSocket);
        return;
    }

    // Forward data until the session ends.
    relay_data(clientSocket, authorizerSocket);

    // Release both sockets owned by this session.
    close(authorizerSocket);
    close(clientSocket);

    logger.log("Listener","Client session ended.");
}

int main(int argc, char* argv[]){


    // Validate argument count
    if (argc != 3) {
        cerr << "Usage: " << argv[0] << " <listen_ip:port> <authorizer_ip:port>" << endl;
        return 1;
    }

    // Validate both addreses
    sockaddr_in listenAddr{};
    sockaddr_in authAddr{};

    if (!parse_address(argv[1], listenAddr, "listening") ||
        !parse_address(argv[2], authAddr, "authorizer")) {

        return 1;
    }

    cout << "Listening address: " << argv[1] << std::endl;
    cout << "Authorizer address: " << argv[2] << std::endl;

    //Create the listening socket
    int listener_socket = socket(AF_INET, SOCK_STREAM, 0);

    if(listener_socket == -1){
        logger.log("Listener","socket");
        return 1;
    }

    // Initialize address (Now handled in parse address)
    /*
    sockaddr_in addr{}; // Connection class declaration
    addr.sin_family = AF_INET; // Conneciton IPv4
    addr.sin_port = htons(8500); // Port in the network byte order
    inet_pton(AF_INET, "0.0.0.0", &addr.sin_addr);  // returns 1 if the address is valid
    */

    int yes = 1; //Surname for 1

    //Allow the port to be reused after restarting the server.
    setsockopt(listener_socket, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes); 

    // Bind the socket to the configured IP and port
    bind(listener_socket, reinterpret_cast<sockaddr*>(&listenAddr),sizeof listenAddr);

    cout << "Server bound to port 8500" << endl;

    // Prepare to connect socket with a maximum amount of connections.
    listen(listener_socket, 64);
    
    cout << "Server is listening..." << endl;
    
    // Constant listening
    while (true) {

        int client = accept(listener_socket, nullptr, nullptr);

    if (client == -1) {

        // Interrupted system call: retry immediately.
        if (errno == EINTR) {
            continue;
        }

        // Invalid listening socket: stop the server.
        if (errno == EBADF ||
            errno == EINVAL ||
            errno == ENOTSOCK) {

            logger.log("Listener","Fatal accept error");
            break;
        }

        // Other errors may be temporary.
        logger.log("Listener","Accept");

        // Avoid continuously retrying without a delay.
        std::this_thread::sleep_for(
            std::chrono::milliseconds(100)
        );

        continue;
    }

        cout << "Client connected!" << endl;

        // Try to create a worker thread for this client.
        std::thread worker;

        try {

            worker = std::thread(handle_session, client, authAddr);

        } catch (const std::system_error& e) {

            // Report the reason the thread could not be created.
            std::cerr << "Failed to create worker thread: "
                    << e.what() << std::endl;

            // No worker was created, so the main thread
            // is still responsible for closing this socket.
            close(client);

            // Continue accepting other clients.
            continue;
        }

        // Transfer session execution to the independent worker.
        worker.detach();
    }

    close(listener_socket);

    return 0;
}