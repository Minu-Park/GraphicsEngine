#include <chrono>
#include <cstdlib>
#include <thread>

// Exits with the code given as the first argument after a short delay, so a pin made right after spawn
// observes a running process and then its exit.
int main(int argc, char** argv)
{
    int exitCode = 0;
    if (argc >= 2) {
        exitCode = std::atoi(argv[1]);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    return exitCode;
}
