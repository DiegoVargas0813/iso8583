#include <iostream>
#include <cerrno>
#include <string>
#include <cstdlib>

// Networking Libraries
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>

using namespace std;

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
        perror("socket");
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
    while(true){ //Infinite loop to listen
        int client = accept(listener_socket, nullptr, nullptr); // When a connection arrives, open new socket.
        if(client == -1) { // Check if client was created without errors
            // Log and continue accepting
            continue;
        }
        cout << "Client connected!" << endl;

        // Temporary: close the client connection.
        // Later, handle_session() will manage this connection.
        close(client);

        cout << "Client disconnected." << endl;
    }

    close(listener_socket);

    return 0;
}