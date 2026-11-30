#include <iostream>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <poll.h>
#include <cerrno>
#include <sys/socket.h>

using namespace std;

int main(){
    //Create the listening socket
    int listener_socket = socket(AF_INET, SOCK_STREAM, 0);

    if(listener_socket == -1){
        /* failed: check errno */
    }

    // The server side
    sockaddr_in addr{}; // Connection class declaration
    addr.sin_family = AF_INET; // Conneciton IPv4
    addr.sin_port = htons(8500); // Port in the network byte order
    inet_pton(AF_INET, "0.0.0.0", &addr.sin_addr);  // returns 1 if the address is valid

    int yes = 1; //Surname for 1

    //Allow the port to be reused after restarting the server.
    setsockopt(listener_socket, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes); 

    // Bind the socket to the configured IP and port
    bind(listener_socket, reinterpret_cast<sockaddr*>(&addr),sizeof addr);

    // Prepare to connect socket with a maximum amount of connections.
    listen(listener_socket, 64);
    
    
    // Constant listening
    while(true){ //Infinite loop to listen
        int client = accept(listener_socket, nullptr, nullptr); // When a connection arrives, open new socket.
        if(client == -1)
    }
}