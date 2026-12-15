// Ip4Boot -- one tap from iOS 6 into Android or mainline Linux on the iPhone 4.
#import <UIKit/UIKit.h>
#import <QuartzCore/QuartzCore.h>
#include <spawn.h>
#include <sys/wait.h>

static NSString *helperPath(void) {
    return [[[NSBundle mainBundle] bundlePath] stringByAppendingPathComponent:@"slate-helper"];
}

static NSString *runHelper(NSString *arg, int *status) {
    int fds[2]; pipe(fds);
    posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    const char *path = [helperPath() fileSystemRepresentation];
    char *argv[] = { (char *)"slate-helper", (char *)[arg UTF8String], NULL };
    pid_t pid; int st = -1;
    int err = posix_spawn(&pid, path, &fa, NULL, argv, NULL);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    NSMutableData *out = [NSMutableData data];
    char buf[512]; ssize_t n;
    while ((n = read(fds[0], buf, sizeof buf)) > 0) [out appendBytes:buf length:n];
    close(fds[0]);
    if (err == 0) waitpid(pid, &st, 0);
    if (status) *status = err ? -1 : (WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    return [[[NSString alloc] initWithData:out encoding:NSUTF8StringEncoding] autorelease];
}

@interface SBController : UIViewController <UIAlertViewDelegate> {
    UILabel *status; UIButton *button, *lbutton; BOOL ready, lready; BOOL wantLinux;
}
@end

@implementation SBController
- (void)loadView {
    CGRect f = [[UIScreen mainScreen] applicationFrame];
    UIView *v = [[[UIView alloc] initWithFrame:f] autorelease];
    v.backgroundColor = [UIColor colorWithRed:0.07 green:0.08 blue:0.10 alpha:1];
    CGFloat w = f.size.width;

    UILabel *title = [[[UILabel alloc] initWithFrame:CGRectMake(20, 60, w - 40, 40)] autorelease];
    title.text = @"Android"; title.textAlignment = UITextAlignmentCenter;
    title.font = [UIFont boldSystemFontOfSize:34];
    title.textColor = [UIColor whiteColor]; title.backgroundColor = [UIColor clearColor];
    [v addSubview:title];

    UILabel *sub = [[[UILabel alloc] initWithFrame:CGRectMake(20, 102, w - 40, 22)] autorelease];
    sub.text = @"Android or Linux from this iPhone 4";
    sub.textAlignment = UITextAlignmentCenter; sub.font = [UIFont systemFontOfSize:15];
    sub.textColor = [UIColor colorWithWhite:0.65 alpha:1]; sub.backgroundColor = [UIColor clearColor];
    [v addSubview:sub];

    button = [UIButton buttonWithType:UIButtonTypeCustom];
    button.frame = CGRectMake(40, 190, w - 80, 64);
    button.backgroundColor = [UIColor colorWithRed:0.20 green:0.55 blue:0.35 alpha:1];
    button.layer.cornerRadius = 12;
    button.titleLabel.font = [UIFont boldSystemFontOfSize:22];
    [button setTitle:@"Boot Android" forState:UIControlStateNormal];
    [button setTitleColor:[UIColor colorWithWhite:1 alpha:0.4] forState:UIControlStateDisabled];
    [button addTarget:self action:@selector(tap) forControlEvents:UIControlEventTouchUpInside];
    [v addSubview:button];

    lbutton = [UIButton buttonWithType:UIButtonTypeCustom];
    lbutton.frame = CGRectMake(40, 270, w - 80, 64);
    lbutton.backgroundColor = [UIColor colorWithRed:0.20 green:0.38 blue:0.62 alpha:1];
    lbutton.layer.cornerRadius = 12;
    lbutton.titleLabel.font = [UIFont boldSystemFontOfSize:22];
    [lbutton setTitle:@"Boot Linux" forState:UIControlStateNormal];
    [lbutton setTitleColor:[UIColor colorWithWhite:1 alpha:0.4] forState:UIControlStateDisabled];
    [lbutton addTarget:self action:@selector(ltap) forControlEvents:UIControlEventTouchUpInside];
    [v addSubview:lbutton];

    status = [[UILabel alloc] initWithFrame:CGRectMake(24, 350, w - 48, 120)];
    status.numberOfLines = 0; status.font = [UIFont systemFontOfSize:15];
    status.textColor = [UIColor colorWithWhite:0.85 alpha:1]; status.backgroundColor = [UIColor clearColor];
    status.textAlignment = UITextAlignmentCenter;
    [v addSubview:status];
    self.view = v;
    [self refresh];
}

- (void)refresh {
    NSString *o = runHelper(@"check", NULL);
    BOOL k = [o rangeOfString:@"kernel 1"].location != NSNotFound;
    BOOL b = [o rangeOfString:@"ibec 1"].location != NSNotFound;
    BOOL s = [o rangeOfString:@"slate 1"].location != NSNotFound;
    ready = k && b && s;
    lready = s && [o rangeOfString:@"linux 1"].location != NSNotFound;
    button.enabled = ready;
    button.alpha = ready ? 1 : 0.5;
    lbutton.enabled = lready;
    lbutton.alpha = lready ? 1 : 0.5;
    status.text = ready
        ? @"When you tap Boot, the screen goes dark.\nWait 3-5 seconds, then press Home once.\n\nTo come back to iOS: hold Power + Home."
        : [NSString stringWithFormat:@"Not installed:%@%@%@\nInstall the boot files from the PC.",
              k ? @"" : @"\n- /kernelcache, /ramdisk, /devicetree",
              b ? @"" : @"\n- /var/root/ip4/kloader, iBEC.upgrade",
              s ? @"" : @"\n- /usr/bin/ip4boot"];
}

- (void)ltap { wantLinux = YES; [self ask:@"Boot Linux?"]; }
- (void)tap { wantLinux = NO; [self ask:@"Boot Android?"]; }
- (void)ask:(NSString *)t {
    UIAlertView *a = [[[UIAlertView alloc] initWithTitle:t
        message:@"iOS will close. When the screen goes dark, wait 3-5 seconds, then press Home once."
        delegate:self cancelButtonTitle:@"Cancel" otherButtonTitles:@"Boot", nil] autorelease];
    [a show];
}

- (void)alertView:(UIAlertView *)a clickedButtonAtIndex:(NSInteger)i {
    if (i != 1) return;
    button.enabled = NO; lbutton.enabled = NO;
    status.text = @"Starting...\n\nScreen goes dark -> wait 3-5 s -> press Home.";
    [self performSelector:@selector(go) withObject:nil afterDelay:0.3];
}

- (void)go {
    int st = 0;
    NSString *o = runHelper(wantLinux ? @"linux" : @"boot", &st);
    if (st != 0) {
        status.text = [NSString stringWithFormat:@"Boot did not start (%d):\n%@", st, o];
        button.enabled = ready; lbutton.enabled = lready;
    }
}
@end

@interface SBApp : UIResponder <UIApplicationDelegate> { UIWindow *window; }
@end
@implementation SBApp
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)o {
    window = [[UIWindow alloc] initWithFrame:[[UIScreen mainScreen] bounds]];
    window.rootViewController = [[[SBController alloc] init] autorelease];
    [window makeKeyAndVisible];
    return YES;
}
- (void)applicationDidBecomeActive:(UIApplication *)app {
    [(SBController *)window.rootViewController refresh];
}
@end

int main(int argc, char **argv) {
    NSAutoreleasePool *p = [[NSAutoreleasePool alloc] init];
    int r = UIApplicationMain(argc, argv, nil, @"SBApp");
    [p release];
    return r;
}
