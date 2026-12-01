# Dummy file to mock an authorizer. It only echoes back whatever message it recieves
import socketserver

class EchoHandler(socketserver.BaseRequestHandler):

    def handle(self):

        print("Client connected:", self.client_address)

        while True:

            data = self.request.recv(4096)
        
            if not data:
                break

            # Return the received bytes unchanged.
            self.request.sendall(data)

        print("Client disconnected:", self.client_address)


with socketserver.ThreadingTCPServer(
    ("127.0.0.1", 8600), EchoHandler
) as server:

    print("Echo server listening on port 8600")
    server.serve_forever()