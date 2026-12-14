///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#import "InstanceCheck.hpp"
#import "InstanceCheckMac.h"
#import "GUI_App.hpp"

// The "data" string of a notification from another instance, as UTF-8. Any process can post the notification,
// so a missing or non-string entry, a string with no UTF-8 form or one longer than the limit is dropped here,
// and handle_message checks the rest.
static bool notification_message_text(NSNotification *msg, std::string &text)
{
	id data = msg.userInfo[@"data"];
	if (data == nil || ![data isKindOfClass:[NSString class]])
	{
		DSKY::OtherInstanceMessageHandler::drop_message(Luminary::InstanceMessageFault::Malformed,
			"the notification carries no string data");
		return false;
	}
	NSString *nstext = (NSString *)data;
	// Every UTF-16 unit is at least one byte of UTF-8, so a longer string is refused before it is converted.
	if ([nstext length] > Luminary::INSTANCE_MESSAGE_MAX_BYTES)
	{
		DSKY::OtherInstanceMessageHandler::drop_message(Luminary::InstanceMessageFault::Oversize,
			"the notification data is " + std::to_string([nstext length]) + " UTF-16 units long");
		return false;
	}
	const char *utf8 = [nstext UTF8String];
	if (utf8 == nullptr)
	{
		DSKY::OtherInstanceMessageHandler::drop_message(Luminary::InstanceMessageFault::Malformed,
			"the notification data has no UTF-8 form");
		return false;
	}
	text = utf8;
	return true;
}

@implementation OtherInstanceMessageHandlerMac

-(instancetype) init
{
	self = [super init];
	return self;
}
-(void)add_observer:(NSString *)version_hash
{
	//NSLog(@"adding observers");
	NSString *nsver = [NSString stringWithFormat: @"%@%@", @"OtherPreFlightInstanceMessage", version_hash];
	[[NSDistributedNotificationCenter defaultCenter] addObserver:self selector:@selector(message_update:) name:nsver object:nil suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
	NSString *nsver2 = [NSString stringWithFormat: @"%@%@", @"OtherPreFlightInstanceClosing", version_hash];
	[[NSDistributedNotificationCenter defaultCenter] addObserver:self selector:@selector(closing_update:) name:nsver2 object:nil suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
	NSString *nsnover = [NSString stringWithFormat: @"%@", @"OtherPreFlightMulticastMessage"];
	[[NSDistributedNotificationCenter defaultCenter] addObserver:self selector:@selector(message_multicast_update:) name:nsnover object:nil suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
}

-(void)message_update:(NSNotification *)msg
{
	std::string text;
	if (!notification_message_text(msg, text))
		return;
	[self bring_forward];
	//pass message
	DSKY::wxGetApp().other_instance_message_handler()->handle_message(text);
}

-(void)message_multicast_update:(NSNotification *)msg
{
	//NSLog(@"message_multicast_update");
	std::string text;
	if (!notification_message_text(msg, text))
		return;
	//pass message
	DSKY::wxGetApp().other_instance_message_handler()->handle_message(text);
}

-(void)closing_update:(NSNotification *)msg
{
	//[self bring_forward];
	//pass message  
	DSKY::wxGetApp().other_instance_message_handler()->handle_message_other_closed();
}

-(void) bring_forward
{
	//demiaturize all windows
	for(NSWindow* win in [NSApp windows])
	{
		if([win isMiniaturized])
		{
			[win deminiaturize:self];
		}
	}
	//bring window to front 
	[[NSApplication sharedApplication] activateIgnoringOtherApps : YES];
}

@end


namespace Luminary
{
// The message as UTF-8, which is how the receiver reads it; nil, and logged, when the text is not valid UTF-8.
static NSString *message_as_utf8(const std::string &msg)
{
	NSString *nsmsg = [NSString stringWithUTF8String:msg.c_str()];
	if (nsmsg == nil)
		NSLog(@"preFlight: the instance message is not valid UTF-8 and was not sent");
	return nsmsg;
}

void multicast_message_mac(const std::string &msg)
{
	NSString *nsmsg = message_as_utf8(msg);
	if (nsmsg == nil)
		return;
	NSString *notifname = [NSString stringWithFormat: @"%@", @"OtherPreFlightMulticastMessage"];
	[[NSDistributedNotificationCenter defaultCenter] postNotificationName:notifname object:nil userInfo:[NSDictionary dictionaryWithObject:nsmsg forKey:@"data"] deliverImmediately:YES];
}

void send_message_mac(const std::string &msg, const std::string &version)
{
	NSString *nsmsg = message_as_utf8(msg);
	if (nsmsg == nil)
		return;
	NSString *nsver = [NSString stringWithCString:version.c_str() encoding:[NSString defaultCStringEncoding]];
	NSString *notifname = [NSString stringWithFormat: @"%@%@", @"OtherPreFlightInstanceMessage", nsver];
	[[NSDistributedNotificationCenter defaultCenter] postNotificationName:notifname object:nil userInfo:[NSDictionary dictionaryWithObject:nsmsg forKey:@"data"] deliverImmediately:YES];
}

void send_message_mac_closing(const std::string &msg, const std::string &version)
{
	NSString *nsmsg = message_as_utf8(msg);
	if (nsmsg == nil)
		return;
	NSString *nsver = [NSString stringWithCString:version.c_str() encoding:[NSString defaultCStringEncoding]];
	NSString *notifname = [NSString stringWithFormat: @"%@%@", @"OtherPreFlightInstanceClosing", nsver];
	[[NSDistributedNotificationCenter defaultCenter] postNotificationName:notifname object:nil userInfo:[NSDictionary dictionaryWithObject:nsmsg forKey:@"data"] deliverImmediately:YES];
}
} // namespace Luminary

namespace DSKY {
using namespace Luminary;

void OtherInstanceMessageHandler::register_for_messages(const std::string &version_hash)
{
	m_impl_osx = [[OtherInstanceMessageHandlerMac alloc] init];
	if(m_impl_osx) {
		NSString *nsver = [NSString stringWithCString:version_hash.c_str() encoding:[NSString defaultCStringEncoding]];
		[(id)m_impl_osx add_observer:nsver];
	}
}

void OtherInstanceMessageHandler::unregister_for_messages()
{
	//NSLog(@"unreegistering other instance messages");
	if (m_impl_osx) {
        [(id)m_impl_osx release];
        m_impl_osx = nullptr;
    } else {
		NSLog(@"warning: unregister instance InstanceCheck notifications not required");
	}
}

void OtherInstanceMessageHandler::bring_instance_forward()
{
	if (m_impl_osx) {
		[(id)m_impl_osx bring_forward];
	}
}
}//namespace DSKY


