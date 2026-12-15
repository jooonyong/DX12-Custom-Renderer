
#include <winsock2.h>
#include <ws2tcpip.h>
#include <minwindef.h>
#include <iostream>

#pragma comment(lib, "Ws2_32.lib")

int main()
{
	WSADATA WsaData{};

	SOCKET ListenSocket = INVALID_SOCKET;
	SOCKADDR_IN ServerAddress{};

	// TODO 1. WinSock 2.2 초기화
	if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0)
	{
		return 1;
	}
	// TODO 2. TCP Socket 생성
	ListenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (ListenSocket == INVALID_SOCKET)
	{
		std::cout << "socket() failed with error: " << WSAGetLastError() << std::endl;
		WSACleanup();
		return 0;
	}

	// TODO 3. ServerAddress 설정
	// IPv4, 127.0.0.1, Port 9000
	ServerAddress.sin_family = AF_INET;
	ServerAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	ServerAddress.sin_port = htons(9000);

	// TODO 4. bind()
	if (bind(ListenSocket, (SOCKADDR*)&ServerAddress, sizeof(ServerAddress)) == SOCKET_ERROR)
	{
		std::cout << "bind() failed with error: " << WSAGetLastError() << std::endl;
		closesocket(ListenSocket);
		WSACleanup();
		return 0;
	}
	// TODO 5. listen()
	if (listen(ListenSocket, SOMAXCONN) == SOCKET_ERROR)
	{
		std::cout << "listen() failed with error: " << WSAGetLastError() << std::endl;
		closesocket(ListenSocket);
		WSACleanup();
		return 0;
	}

	std::cout << "Server Started" << std::endl;
	std::cout << "Waiting for Client..." << std::endl;

	SOCKADDR_IN ClientAddress{};
	SOCKET ClientSocket = accept(ListenSocket, (SOCKADDR*)&ClientAddress, nullptr);
	if (ClientSocket == INVALID_SOCKET)
	{
		std::cout << "accept() failed with error: " << WSAGetLastError() << std::endl;
		closesocket(ListenSocket);
		WSACleanup();
		return 0;
	}
	std::cout << "Client Connected" << std::endl;

	std::cin.get();
	closesocket(ClientSocket);

	// TODO 6. Socket 해제 및 WinSock 정리
	closesocket(ListenSocket);
	WSACleanup();

	return 0;
}
