/*
 * @Author: Yangchuang
 * @Date: 2022-03-14 11:20:49
 * @Last Modified by:   Yangchuang
 * @Last Modified time: 2022-03-14 11:20:49
 */


#include "MainWindow.h"
#include "../TextureManager.h"
#include "../NetAppManager.h"


namespace JXEngine
{


	JXEngine::MainWindow::MainWindow()
	{
		init();
	}

	MainWindow::~MainWindow()
	{
	}

	void MainWindow::init()
	{   
        mInputStr[0] = '\0';
        mClearColor = ImVec4(0.45f, 0.55f, 0.60f, 1.00f);
	}



	void MainWindow::draw()
	{

        ImGuiIO& io = ImGui::GetIO();

        // 1. Show the big demo window (Most of the sample code is in ImGui::ShowDemoWindow()! You can browse its code to learn more about Dear ImGui!).
        if (mShowDemoWin)
            ImGui::ShowDemoWindow(&mShowDemoWin);

        // 2. Show a simple window that we create ourselves. We use a Begin/End pair to create a named window.
        {
            static float f = 0.0f;
            static int counter = 0;

            ImGui::Begin("Hello, world!");                          // Create a window called "Hello, world!" and append into it.

            ImGui::Text("This is some useful text.");               // Display some text (you can use a format strings too)
            ImGui::Checkbox("Demo Window", &mShowDemoWin);      // Edit bools storing our window open/close state
            ImGui::Checkbox("Another Window", &mShowOtherWin);

            ImGui::SliderFloat("float", &f, 0.0f, 1.0f);            // Edit 1 float using a slider from 0.0f to 1.0f
            ImGui::ColorEdit3("clear color", (float*)&mClearColor); // Edit 3 floats representing a color

            if (ImGui::Button("Button"))                            // Buttons return true when clicked (most widgets return true when edited/activated)
                counter++;
            ImGui::SameLine();
            ImGui::Text("counter = %d", counter);

            ImGui::Text("Application average %.3f ms/frame (%.1f FPS)", 1000.0f / io.Framerate, io.Framerate);
            ImGui::End();
        }

        // 3. Show another simple window.
        if (mShowOtherWin)
        {
            ImGui::Begin("Another Window", &mShowOtherWin);   // Pass a pointer to our bool variable (the window will have a closing button that will clear the bool when clicked)
            ImGui::Text("Hello from another window!");
            if (ImGui::Button("Close Me"))
                mShowOtherWin = false;
            ImGui::End();
        }

        {
            ImGui::Begin("Test Window");

            ImGui::Text(u8"测试中文显示");

               
            ImGui::InputTextMultiline("聊天", mInputStr, IM_ARRAYSIZE(mInputStr), ImVec2(0, 80), 0 );
            if (ImGui::Button("tcp发送"))
            {
                int strLen = strlen(mInputStr);
                if (strLen > 0)
                {
                    char* strCopy = new char[strLen + 1];
                    memcpy(strCopy, mInputStr, strLen);
                    strCopy[strLen] = '\0';
                    JXNet::NetAppManager::getInstance()->send_tcp_data(strCopy, strLen + 1);
                }
            } 
            if (ImGui::Button("udp发送"))
            {
                int strLen = strlen(mInputStr);
                if (strLen > 0)
                {
                    //零拷贝：直接申请预留信道头与消息号的发送包，把载荷写进去后提交
                    JXNet::UdpSendPacket* packet = JXNet::NetAppManager::getInstance()->alloc_udp_packet(
                        (unsigned int)strLen + 1, JXNet::MessageId::MSG_NONE, false);
                    if (packet != nullptr)
                    {
                        memcpy(packet->payloadStart(), mInputStr, (size_t)strLen + 1);
                        JXNet::NetAppManager::getInstance()->submit_udp_packet(packet);
                    }
                }
            }
            


            JXEngine::TextureInfo* texInfo = JXEngine::TexturetManager::getInstance()->loadTexture("test.png");
            if (texInfo)
                ImGui::Image((ImTextureID)texInfo->texId, ImVec2((float)texInfo->texW, (float)texInfo->texH));


            ImGui::End();


        }

	}

	

} //namespace JXEngie





