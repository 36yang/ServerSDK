/*
 * @Author: Yangchuang 
 * @Date: 2022-03-14 11:20:54 
 * @Last Modified by:   Yangchuang 
 * @Last Modified time: 2022-03-14 11:20:54 
 */

#ifndef __JXNet_User_h_
#define __JXNet_User_h_

#include <string>
#include <vector>




namespace JXNet
{
	
	


	class User
	{

	public:	
		User();

		//必须是虚函数，否则子类不能正确析构
		virtual ~User();
	

	
		

	protected:
	


	private:
		std::string name;
		std::string password;
		std::uint64_t registerTime;

		void* pCustomData;
	
	};




}




#endif // #ifndef __NetAppManager_h_
