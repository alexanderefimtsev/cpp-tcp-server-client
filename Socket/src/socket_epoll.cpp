#include "TcpServer.hpp"
#include "my_utils.hpp"
#include <exception>

int main() {
	try {
		TcpServer server{3};
		return server.Run();
	} catch (const std::exception& e) {
		Log(e.what());
		return 1;
	}
}