# Host tests for the logic that has no Arduino dependency.
#   make -C test        build and run
CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -O1 -I../src

run: host_tests
	./host_tests

host_tests: host_tests.cpp ../src/apps.cpp ../src/dns_parse.cpp ../src/adblock.cpp ../src/shaper.h ../src/blockring.h ../src/blocklog.h ../src/channel_score.h ../src/dns_cache.h ../src/schedule_logic.h ../src/bootlog.h ../src/history_logic.h ../src/blocklist_data.h
	$(CXX) $(CXXFLAGS) -o $@ host_tests.cpp ../src/apps.cpp ../src/dns_parse.cpp ../src/adblock.cpp

clean:
	rm -f host_tests

# Encrypted backup tests (need mbedtls on the PC: sudo apt install libmbedtls-dev)
backup: backup_tests
	./backup_tests

backup_tests: backup_tests.cpp ../src/backup_crypto.cpp ../src/backup_crypto.h
	$(CXX) -std=c++17 -Wall -Wextra -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ backup_tests.cpp ../src/backup_crypto.cpp -lmbedcrypto
