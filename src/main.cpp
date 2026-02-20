#include "HomeSpan.h"
#include "bw0030.h"             // include the appropriate file to identify the device being built

struct DEV_Identify : Service::AccessoryInformation {

  int nBlinks;                    // number of times to blink built-in LED in identify routine
  SpanCharacteristic *identify;   // reference to the Identify Characteristic
  
  DEV_Identify(const char *name, const char *manu, const char *sn, const char *model, const char *version, int nBlinks) : Service::AccessoryInformation(){
    
    new Characteristic::Name(name);                   // create all the required Characteristics with values set based on above arguments
    new Characteristic::Manufacturer(manu);
    new Characteristic::SerialNumber(sn);    
    new Characteristic::Model(model);
    new Characteristic::FirmwareRevision(version);
    identify=new Characteristic::Identify();          // store a reference to the Identify Characteristic for use below

    nBlinks=nBlinks;                            // store the number of times to blink the LED

    pinMode(homeSpan.getStatusPin(),OUTPUT);          // make sure LED is set for output
  }

  boolean update(){
    LOG1("Identify called\n");
    for(int i=0;i<nBlinks;i++){
      digitalWrite(homeSpan.getStatusPin(),LOW);
      delay(250);
      digitalWrite(homeSpan.getStatusPin(),HIGH);
      delay(250);
    }

    return(true);                               // return true
    
  } // update
  
};

struct DEV_GarageDoor : Service::GarageDoorOpener {     // A Garage Door Opener

	int triggerPin;
	int openPin;
	int closedPin;
	int doorIsClosed, doorIsOpen;
	unsigned long triggerMillis = 0;
	unsigned long contactLastRead = 0;
	unsigned long contactLastChange = 0;
	bool contactChanged = false;

	SpanCharacteristic *current;            // reference to the Current Door State Characteristic (specific to Garage Door Openers)
	SpanCharacteristic *target;             // reference to the Target Door State Characteristic (specific to Garage Door Openers)  
	SpanCharacteristic *obstruction;        // reference to the Obstruction Detected Characteristic (specific to Garage Door Openers)

	DEV_GarageDoor(int tPin, int oPin, int cPin) : Service::GarageDoorOpener(){       // constructor() method

		triggerPin = tPin;
		openPin = oPin;
		closedPin = cPin;
		pinMode(triggerPin, OUTPUT);
		digitalWrite(triggerPin, TRIGGER_PIN_INVERTED);
		pinMode(openPin, INPUT_MODE);
		pinMode(closedPin, INPUT_MODE);

		current=new Characteristic::CurrentDoorState(1);              // initial value of 1 means closed
		target=new Characteristic::TargetDoorState(1);                // initial value of 1 means closed
		obstruction=new Characteristic::ObstructionDetected(false);   // initial value of false means NO obstruction is detected
		
		Serial.print("Configuring Garage Door Opener");   // initialization message
		Serial.print("\n");

	} // end constructor

	void trigger() {
		triggerMillis = millis();
		digitalWrite(triggerPin, !TRIGGER_PIN_INVERTED);
	}

	void updateTrigger() {
		if (triggerMillis == 0) {
			return;
		}
		
		if ((millis() - triggerMillis) >= 250 ) {
			triggerMillis = 0;
			digitalWrite(triggerPin, TRIGGER_PIN_INVERTED);
			return;
		}
	}
	void updateContacts() {
		unsigned long t = millis();
		if (t > contactLastRead + 1000) {
			contactLastRead = t;
			bool newOpen = !digitalRead(openPin);
			bool newClosed = !digitalRead(closedPin);

			if (doorIsClosed != newClosed || doorIsOpen != newOpen) {
				doorIsClosed = newClosed;
				doorIsOpen = newOpen;
				contactLastChange = t;
				contactChanged = true;
			} else {
				contactChanged = false;
			}
		}
	}

	boolean update() { 											// update() method
		if(target->getNewVal()==0 && doorIsClosed){                     // if the target-state value is set to 0, HomeKit is requesting the door to be in open position
			LOG1("Opening Garage Door\n");
			trigger();
			current->setVal(2);
			obstruction->setVal(false);
		} else if (target->getNewVal()==1 && doorIsOpen) {
			LOG1("Closing Garage Door\n");                	// else the target-state value is set to 1, and HomeKit is requesting the door to be in the closed position
			trigger();
			current->setVal(3);
			obstruction->setVal(false);
		} else if (!doorIsClosed && !doorIsOpen) trigger(); // if somewhere in between tigger it either way.
		return(true);                               	// return true
  	} // update

  	void loop() {                                     	// loop() method

		updateTrigger();
		updateContacts();

		if (doorIsClosed && current->getVal() == 3) {		// door is closing and fully closed
			current->setVal(1);	
			LOG1("door is closed\n");
			return;
		}

		if (doorIsOpen && current->getVal() == 2) {		// door is opening and fully open
			current->setVal(0);	
			LOG1("door is open\n");
			return;
		}

		if (!doorIsOpen && current->getVal() == 0 && target->getVal() == 0) {		// supposed to be open but not. Externally initiated, we need to catch up
			target->setVal(1);
			current->setVal(3);
			LOG1("Was open, now closing\n");
			return;
		}

		if (!doorIsClosed && current->getVal() == 1 && target->getVal() == 1) {		// supposed to be closed but not. Externally initiated, we need to catch up
			target->setVal(0);
			current->setVal(2);
			LOG1("Was closed, now opening\n");
			return;
		}

		if (target->timeVal() > 20000 && !doorIsOpen && !doorIsClosed && current->getVal() != 4 ) {	// for some reason we are not working
			current->setVal(4);                             								// set the curent-state to stopped
			obstruction->setVal(true);
			LOG1("Door is stopped\n");
			return;
		} 
		if (millis() >= contactLastChange + 3000){
			if (doorIsClosed ) {
				current->setVal(1);	
			}
			if (doorIsOpen) {
				current->setVal(0);
			}
			return;
		}
		if ( current->getVal() == 4) {
			if (doorIsOpen) {
				current->setVal(0);
				target->setVal(0);
				obstruction->setVal(false);
				LOG1("returned to open\n");
			}
			if (doorIsClosed) {
				current->setVal(1);
				target->setVal(1);
				obstruction->setVal(false);
				LOG1("returned to closed\n");
			}
		}
	} // loop
	
};

void setup() {

	Serial.begin(115200);

	homeSpan.setStatusPin(STATUS_PIN);
	homeSpan.setControlPin(CONTROL_PIN);
	homeSpan.setPairingCode(CODE);
	homeSpan.enableOTA();
	homeSpan.setSketchVersion(VERSION);

	homeSpan.begin(Category::GarageDoorOpeners, "HomeSpan Garage Door Controller");

	new SpanAccessory();
		new DEV_Identify(ACC_NAME, MANU, SN, ID, VERSION, BLINKS);
		new Service::HAPProtocolInformation();
			new Characteristic::Version("1.1.0");
		new DEV_GarageDoor(TRIGGER_PIN, OPEN_PIN, CLOSED_PIN);

}

void loop() {
	homeSpan.poll();
}