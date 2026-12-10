#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <iostream>
#include <ostream>

int main() {
	boost::asio::io_context iocontext;
	std::cout << "Porgamm started" << std::endl;

	boost::asio::post(iocontext, [] { std::cout << "Hanler executed\n"; });
	
	std::cout << "Before run" << std::endl;

	iocontext.run();
	
	std::cout << "After run" << std::endl;
	return 0;
} 