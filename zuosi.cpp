// 作死脚本v2

#include <iostream>
#include <windows.h>
using namespace std;

void xxx()
{
	for (int i = 0; i < 1000; i++)
	{
		int* a = new int[50];
		a = nullptr;
	}
	xxx();
}

LONG WINAPI VectoredExceptionHandlerCallback(PEXCEPTION_POINTERS exPtr)
{
	xxx();
	return EXCEPTION_CONTINUE_EXECUTION;
}

int main()
{
	AddVectoredExceptionHandler(1, VectoredExceptionHandlerCallback);
	xxx();
	return 0;
}