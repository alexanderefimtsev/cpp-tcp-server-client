#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <ios>
#include <iostream>
#include <ostream>

namespace asio = boost::asio;

int main() {
	std::cout << std::boolalpha;
	// 1
	asio::io_context iocontext;
	auto work_guard = asio::make_work_guard(iocontext);
	
	// 2
	auto rc = iocontext.poll();
	std::cout << "poll: " << rc << std::endl; // 0

	// 3
	asio::post(iocontext, [] { std::cout << "Handler 1\n"; });

	// 4
	rc = iocontext.run_one();
	std::cout << "run_one: " << rc << std::endl;

	// 5
	std::cout << "stopped 1: " << iocontext.stopped() << std::endl;

	// 6
	asio::post(iocontext, [&iocontext, &work_guard] {
		std::cout << "Handler 2\n";
		asio::post(iocontext, [&work_guard] {
			std::cout << "Handler 3" << std::endl;
			work_guard.reset();
		});
		iocontext.stop();
	});

	// 7
	rc = iocontext.run();
	std::cout << "run 1: " << rc << std::endl;

	// 8
	std::cout << "stopped 2: " << iocontext.stopped() << std::endl;

	// 9
	std::cout << "owns_work 1: " << work_guard.owns_work() << std::endl;

	// 10
	rc = iocontext.poll_one();
	std::cout << "poll_one: " << rc << std::endl;

	// 11
	iocontext.restart();

	// 12
	std::cout << "stopped 3: " << iocontext.stopped() << std::endl;

	// 13
	rc = iocontext.run();
	std::cout << "run 2: " << rc << std::endl;

	// 14
	std::cout << "owns_work 2: " << work_guard.owns_work() << std::endl;

	// 15
	std::cout << "stopped 4: " << iocontext.stopped() << std::endl;

	return 0;
}