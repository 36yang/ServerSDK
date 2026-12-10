/*
 * @Author: Yangchuang 
 * @Date: 2022-03-14 11:20:54 
 * @Last Modified by:   Yangchuang 
 * @Last Modified time: 2022-03-14 11:20:54 
 */

#ifndef __MainWindow_h_
#define __MainWindow_h_

#include <imgui/imgui.h>

namespace JXEngine
{
	
	class MainWindow
	{
	public:
		MainWindow();

		virtual ~MainWindow();
		

		void draw();

	protected:
		void init();

	private:

		bool mShowDemoWin = true;
		bool mShowOtherWin = true;

		ImVec4 mClearColor;

		//输入框输入的文本
		char mInputStr[512];

	};

	


	


}




#endif // #ifndef __MainWindow_h_
